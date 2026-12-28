#pragma once

#include "lhiew/types.h"

#include <stddef.h>

typedef struct viewerStartupOptions {
    int has_mode;
    editorMode mode;
    int prefer_mz;               /* --mz: inspect DOS MZ stub of dual-header EXE. */
    const char *offset;          /* --offset or /O[thc]=... value, or NULL. */
    const char *arch;            /* --arch ID, or NULL. */
    const char *ini_path;        /* --ini PATH, or NULL. */
    const char *sav_path;        /* --sav PATH, or NULL. */
    const char *macro_path;      /* --macro PATH or /MACRO0=PATH, or NULL. */
    const char *file_path;       /* Positional FILE operand, or NULL. */
} viewerStartupOptions;

/* Parse an INI file ([HiewIni ...] / key = value) into global_cfg.
   XlatFile and HelpFile are relative to the INI file; if one of them does not load,
   the status message says so and the other settings still apply.
   Returns 1 on success, 0 if the file could not be opened. */
int config_load_ini(const char *path);

/* Apply one setting of the text view: Wrap, LineFeed, Tab, TabSize or Utf8. Returns zero,
   changing nothing, for another key or a value that it does not take. */
int config_set_text_option(const char *key, const char *val);

/* Auto-load ./lhiew.ini or $XDG_CONFIG_HOME/lhiew/lhiew.ini (or
   $HOME/.config/lhiew/lhiew.ini) when present. Never fails if absent;
   returns 1 if a config file was loaded, 0 otherwise. */
int config_load_default_ini(void);

/* Save active filename, cursor offset, mode, manual architecture override,
   disassembly toggles, and per-mode bookmarks to path (or global_cfg.sav_path
   or "lhiew.sav" when path is NULL or empty). Returns 1 on success, 0 on error. */
int config_save_session(const char *path);

/* Load session state from path and restore file, cursor, mode, architecture,
   disassembly toggles, and per-mode bookmarks. Returns 1 on success, 0 on error. */
int config_load_session(const char *path);

/* Nonzero if arg is a recognized interactive viewer startup flag (--mode,
   --offset, --arch, --ini, --sav, --macro, /MACRO0=..., or /O[thc][=...]). */
int config_is_viewer_flag(const char *arg);

/* Parse interactive viewer startup arguments (argv[1..argc-1]) into out.
   Returns 1 on success; on error writes a message into error and returns 0. */
int config_parse_viewer_args(int argc, char *argv[], viewerStartupOptions *out,
                             char *error, size_t error_size);

/* Apply parsed startup options to global_cfg. Returns 1 on success; on error
   writes a message into error and returns 0. */
int config_apply_startup(const viewerStartupOptions *opts,
                         char *error, size_t error_size);
