#include "lhiew/types.h"
#include "lhiew/config.h"
#include "lhiew/architecture.h"
#include "lhiew/bookmarks.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/help.h"
#include "lhiew/input.h"
#include "lhiew/macros.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "lhiew/xlat.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#if defined(__GNUC__) || defined(__clang__)
#define CONFIG_PRINTF_LIKE __attribute__((format(printf, 3, 4)))
#else
#define CONFIG_PRINTF_LIKE
#endif

CONFIG_PRINTF_LIKE static void set_error(char *buf, size_t size, const char *fmt, ...) {
    if (!buf || !size)
        return;
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, size, fmt, args);
    va_end(args);
}

static char *trim_whitespace(char *s) {
    while (*s && isspace((unsigned char)*s))
        s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1]))
        s[--len] = '\0';
    return s;
}

static void strip_ini_comment(char *s) {
    for (char *p = s; *p; ++p) {
        if (*p == ';' || *p == '#') {
            *p = '\0';
            break;
        }
    }
}

static int parse_bool(const char *val, int *out) {
    if (!strcasecmp(val, "on") || !strcasecmp(val, "true") ||
        !strcasecmp(val, "yes") || !strcmp(val, "1")) {
        *out = 1;
        return 1;
    }
    if (!strcasecmp(val, "off") || !strcasecmp(val, "false") ||
        !strcasecmp(val, "no") || !strcmp(val, "0")) {
        *out = 0;
        return 1;
    }
    return 0;
}

static int parse_mode_value(const char *val, editorMode *out) {
    if (!strcasecmp(val, "text")) {
        *out = TEXT_MODE;
        return 1;
    }
    if (!strcasecmp(val, "hex")) {
        *out = HEX_MODE;
        return 1;
    }
    if (!strcasecmp(val, "code") || !strcasecmp(val, "disasm") ||
        !strcasecmp(val, "decode") || !strcasecmp(val, "asm")) {
        *out = DISASSEMBLER_MODE;
        return 1;
    }
    return 0;
}

static const char *mode_to_string(editorMode mode) {
    switch (mode) {
        case TEXT_MODE: return "Text";
        case HEX_MODE: return "Hex";
        case DISASSEMBLER_MODE: return "Code";
    }
    return "Text";
}

static int parse_size_base(const char *val, int base, size_t *out) {
    if (!val || !val[0])
        return 0;
    if (val[0] == '-' || val[0] == '+')
        return 0;
    char *end = NULL;
    errno = 0;
    unsigned long long parsed = strtoull(val, &end, base);
    if (end == val || *end != '\0' || errno != 0 || (size_t)parsed != parsed)
        return 0;
    *out = (size_t)parsed;
    return 1;
}

int config_set_text_option(const char *key, const char *val) {
    int flag = 0, automatic = !strcasecmp(val, "auto");
    if (!strcasecmp(key, "Wrap")) {
        if (!automatic && !parse_bool(val, &flag))
            return 0;
        global_cfg.text_rows = automatic ? TEXT_ROWS_AUTO
            : flag ? TEXT_ROWS_WRAPPED : TEXT_ROWS_LINES;
    } else if (!strcasecmp(key, "LineFeed")) {
        static const char *const names[] = {
            [TEXT_ENDING_AUTO] = "auto", [TEXT_ENDING_CRLF] = "crlf", [TEXT_ENDING_LF] = "lf",
            [TEXT_ENDING_CR] = "cr", [TEXT_ENDING_NONE] = "none",
        };
        size_t ending = 0, count = sizeof(names) / sizeof(names[0]);
        while (ending < count && strcasecmp(val, names[ending]))
            ending++;
        if (ending == count)
            return 0;
        global_cfg.text_ending = (textLineEnding)ending;
    } else if (!strcasecmp(key, "Tab")) {
        if (!automatic && !parse_bool(val, &flag))
            return 0;
        global_cfg.text_tabs = automatic ? TEXT_TABS_AUTO : flag ? TEXT_TABS_ON : TEXT_TABS_OFF;
    } else if (!strcasecmp(key, "TabSize")) {
        size_t size = 0;
        if (!parse_size_base(val, 10, &size) || size < 1 || size > TEXT_TAB_SIZE_MAX)
            return 0;
        global_cfg.text_tab_size = size;
    } else if (!strcasecmp(key, "Utf8")) {
        if (!parse_bool(val, &flag))
            return 0;
        global_cfg.text_utf8 = flag;
    } else {
        return 0;
    }
    return 1;
}

/* What went wrong in the last INI file, for a message once the file is open. */
static char ini_error[200];

/* Paths in an INI file are relative to the folder that holds it. */
static int path_beside_ini(const char *ini, const char *name, char *out, size_t size) {
    const char *slash = strrchr(ini, '/');
    int folder = name[0] == '/' || !slash ? 0 : (int)(slash - ini + 1);
    int written = snprintf(out, size, "%.*s%s", folder, ini, name);
    return written > 0 && (size_t)written < size;
}

static void load_ini_resource(const char *ini, const char *name, const char *what,
                              int (*load)(const char *path)) {
    char path[SAV_PATH_MAX];
    if (!path_beside_ini(ini, name, path, sizeof(path)) || !load(path))
        set_error(ini_error, sizeof(ini_error), "Cannot load %s from '%.120s'", what, name);
}

/* Hiew writes the keys in quotes. */
static int set_jump_table(const char *val) {
    char keys[JUMP_TABLE_MAX + 2];                   /* Room to notice one key too many. */
    size_t length = strlen(val);
    if (length > 1 && val[0] == '"' && val[length - 1] == '"') {
        val++;
        length -= 2;
    }
    if (length >= sizeof(keys))
        return 0;
    memcpy(keys, val, length);
    keys[length] = '\0';
    return disassembler_set_jump_table(keys);
}

static void apply_ini_kv(const char *ini, const char *key, const char *val,
                         size_t *xlat_table, int *vmm_explicit) {
    int flag = 0;
    if (!strcasecmp(key, "StartMode")) {
        editorMode mode;
        if (parse_mode_value(val, &mode))
            global_cfg.mode = mode;
    } else if (!strcasecmp(key, "DefaultCodesize")) {
        size_t bits = 0;
        if (parse_size_base(val, 10, &bits)) {
            if (bits == 16)
                global_cfg.disassembler_mode = MODE_LONG_COMPAT_16;
            else if (bits == 32)
                global_cfg.disassembler_mode = MODE_LONG_COMPAT_32;
            else if (bits == 64)
                global_cfg.disassembler_mode = MODE_LONG_COMPAT_64;
            global_cfg.default_x86_mode = global_cfg.disassembler_mode;
        }
    } else if (!strcasecmp(key, "IntelSyntax")) {
        if (parse_bool(val, &flag))
            global_cfg.intel_syntax = flag;
    } else if (!strcasecmp(key, "JumpTable")) {
        if (!set_jump_table(val))
            set_error(ini_error, sizeof(ini_error),
                      "JumpTable takes different digits and letters, not %.60s", val);
    } else if (!strcasecmp(key, "PackNops")) {
        if (parse_bool(val, &flag))
            global_cfg.pack_nops = flag;
    } else if (!strcasecmp(key, "PackInt3")) {
        if (parse_bool(val, &flag))
            global_cfg.pack_int3 = flag;
    } else if (!strcasecmp(key, "MinStringLength")) {
        size_t min_len = 0;
        if (parse_size_base(val, 10, &min_len) && min_len >= STRINGS_MIN_LENGTH_DEFAULT)
            global_cfg.strings_min_length = min_len;
    } else if (!strcasecmp(key, "SaveEditUndo")) {
        if (parse_bool(val, &flag))
            global_cfg.save_edit_undo = flag;
    } else if (!strcasecmp(key, "Mouse")) {
        if (parse_bool(val, &flag))
            terminal_set_mouse(flag);
    } else if (!strcasecmp(key, "ClipboardExternal")) {
        if (parse_bool(val, &flag))
            global_cfg.clipboard_external = flag;
    } else if (!strcasecmp(key, "XlatFile")) {
        load_ini_resource(ini, val, "character tables", xlat_load_file);
    } else if (!strcasecmp(key, "XlatTableIndex")) {
        (void)parse_size_base(val, 10, xlat_table);
    } else if (!strcasecmp(key, "HelpFile")) {
        load_ini_resource(ini, val, "help", help_load_file);
    } else if (!strcasecmp(key, "VmmFile")) {
        *vmm_explicit = 1;
        load_ini_resource(ini, val, "VxD service names", disassembler_load_vmm_file);
    } else {
        (void)config_set_text_option(key, val);
    }
}

int config_load_ini(const char *path) {
    if (!path || !path[0])
        return 0;
    FILE *fp = fopen(path, "r");
    if (!fp)
        return 0;

    ini_error[0] = '\0';
    size_t xlat_table = 0;
    int vmm_explicit = 0;
    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        char *s = trim_whitespace(line);
        if (!s[0] || s[0] == ';' || s[0] == '#' || s[0] == '[')
            continue;
        strip_ini_comment(s);
        char *eq = strchr(s, '=');
        if (!eq)
            continue;
        *eq = '\0';
        char *key = trim_whitespace(s);
        char *val = trim_whitespace(eq + 1);
        if (key[0] && val[0])
            apply_ini_kv(path, key, val, &xlat_table, &vmm_explicit);
    }
    fclose(fp);
    if (!vmm_explicit) {
        char vmm_path[SAV_PATH_MAX];
        if (path_beside_ini(path, "hiew.vmm", vmm_path, sizeof(vmm_path)) &&
            access(vmm_path, R_OK) == 0)
            load_ini_resource(path, "hiew.vmm", "VxD service names", disassembler_load_vmm_file);
    }
    /* The index counts the tables of XlatFile, which may come after it. */
    if (xlat_table && !xlat_select(xlat_table) && !ini_error[0])
        set_error(ini_error, sizeof(ini_error), "XlatTableIndex %zu is past the last table, %zu",
                  xlat_table, xlat_count() - 1);
    if (ini_error[0])
        editor_set_status_message("%s", ini_error);
    return 1;
}

int config_load_default_ini(void) {
    if (config_load_ini("./lhiew.ini"))
        return 1;
    char path[SAV_PATH_MAX];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        int written = snprintf(path, sizeof(path), "%s/lhiew/lhiew.ini", xdg);
        if (written > 0 && (size_t)written < sizeof(path) && config_load_ini(path))
            return 1;
    } else {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            int written = snprintf(path, sizeof(path), "%s/.config/lhiew/lhiew.ini", home);
            if (written > 0 && (size_t)written < sizeof(path) && config_load_ini(path))
                return 1;
        }
    }
    return 0;
}

static void store_sav_path(const char *path) {
    if (!path || !path[0])
        return;
    size_t len = strlen(path);
    if (len >= sizeof(global_cfg.sav_path))
        len = sizeof(global_cfg.sav_path) - 1;
    memcpy(global_cfg.sav_path, path, len);
    global_cfg.sav_path[len] = '\0';
}

int config_save_session(const char *path) {
    const char *target = (path && path[0]) ? path
                       : (global_cfg.sav_path[0] ? global_cfg.sav_path : "lhiew.sav");
    FILE *fp = fopen(target, "w");
    if (!fp) {
        editor_set_status_message("Cannot save session '%s': %s", target, strerror(errno));
        return 0;
    }

    fprintf(fp, "[LhiewSession 1]\n");
    if (global_cfg.filename)
        fprintf(fp, "File = %s\n", global_cfg.filename);
    fprintf(fp, "Offset = 0x%zx\n", global_cfg.cur_byte);
    fprintf(fp, "Mode = %s\n", mode_to_string(global_cfg.mode));
    fprintf(fp, "ArchManual = %d\n", global_cfg.architecture_manual ? 1 : 0);
    if (global_cfg.architecture_manual) {
        const architectureProfile *profile = architecture_active_profile();
        if (profile && profile->id)
            fprintf(fp, "Arch = %s\n", profile->id);
    }
    fprintf(fp, "IntelSyntax = %s\n", global_cfg.intel_syntax ? "On" : "Off");
    fprintf(fp, "PackNops = %s\n", global_cfg.pack_nops ? "On" : "Off");
    fprintf(fp, "PackInt3 = %s\n", global_cfg.pack_int3 ? "On" : "Off");
    fprintf(fp, "SaveEditUndo = %s\n", global_cfg.save_edit_undo ? "On" : "Off");

    for (size_t m = 0; m < BOOKMARK_MODE_COUNT; ++m) {
        fprintf(fp, "BookmarkActive%zu = %zu\n", m, global_cfg.bookmarks[m].active);
        for (size_t s = 0; s < BOOKMARK_COUNT; ++s) {
            const editorBookmark *bm = &global_cfg.bookmarks[m].slots[s];
            if (bm->valid) {
                fprintf(fp, "Bookmark%zu_%zu = 0x%zx 0x%zx\n", m, s,
                        bm->cur_byte, bm->rowoff);
            }
        }
    }

    int err = ferror(fp);
    if (fclose(fp) != 0 || err) {
        editor_set_status_message("Cannot save session '%s': %s", target, strerror(errno));
        return 0;
    }
    store_sav_path(target);
    editor_set_status_message("Saved session to %s", target);
    return 1;
}

int config_load_session(const char *path) {
    if (!path || !path[0])
        return 0;
    FILE *fp = fopen(path, "r");
    if (!fp) {
        editor_set_status_message("Cannot open session '%s': %s", path, strerror(errno));
        return 0;
    }

    char file_path[SAV_PATH_MAX] = {0};
    char arch_id[64] = {0};
    int has_offset = 0;
    size_t saved_offset = 0;
    int has_mode = 0;
    editorMode saved_mode = TEXT_MODE;
    int arch_manual = 0;
    int has_intel = 0, intel_val = 0;
    int has_pack_nops = 0, pack_nops_val = 0;
    int has_pack_int3 = 0, pack_int3_val = 0;
    int has_save_undo = 0, save_undo_val = 0;
    modeBookmarks saved_bm[BOOKMARK_MODE_COUNT];
    memset(saved_bm, 0, sizeof(saved_bm));

    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        char *s = trim_whitespace(line);
        if (!s[0] || s[0] == ';' || s[0] == '#' || s[0] == '[')
            continue;
        char *eq = strchr(s, '=');
        if (!eq)
            continue;
        *eq = '\0';
        char *key = trim_whitespace(s);
        char *val = trim_whitespace(eq + 1);
        if (!key[0] || !val[0])
            continue;

        if (!strcasecmp(key, "File")) {
            size_t len = strlen(val);
            if (len < sizeof(file_path))
                memcpy(file_path, val, len + 1);
        } else if (!strcasecmp(key, "Offset")) {
            if (parse_size_base(val, 0, &saved_offset))
                has_offset = 1;
        } else if (!strcasecmp(key, "Mode")) {
            if (parse_mode_value(val, &saved_mode))
                has_mode = 1;
        } else if (!strcasecmp(key, "ArchManual")) {
            int flag = 0;
            if (parse_bool(val, &flag))
                arch_manual = flag;
        } else if (!strcasecmp(key, "Arch")) {
            size_t len = strlen(val);
            if (len < sizeof(arch_id))
                memcpy(arch_id, val, len + 1);
        } else if (!strcasecmp(key, "IntelSyntax")) {
            if (parse_bool(val, &intel_val))
                has_intel = 1;
        } else if (!strcasecmp(key, "PackNops")) {
            if (parse_bool(val, &pack_nops_val))
                has_pack_nops = 1;
        } else if (!strcasecmp(key, "PackInt3")) {
            if (parse_bool(val, &pack_int3_val))
                has_pack_int3 = 1;
        } else if (!strcasecmp(key, "SaveEditUndo")) {
            if (parse_bool(val, &save_undo_val))
                has_save_undo = 1;
        } else if (!strncasecmp(key, "BookmarkActive", 14)) {
            size_t m = 0, active = 0;
            if (parse_size_base(key + 14, 10, &m) && m < BOOKMARK_MODE_COUNT &&
                parse_size_base(val, 10, &active) && active <= BOOKMARK_COUNT)
                saved_bm[m].active = active;
        } else if (!strncasecmp(key, "Bookmark", 8)) {
            char *underscore = strchr(key + 8, '_');
            if (underscore) {
                *underscore = '\0';
                size_t m = 0, slot = 0;
                if (parse_size_base(key + 8, 10, &m) && m < BOOKMARK_MODE_COUNT &&
                    parse_size_base(underscore + 1, 10, &slot) && slot < BOOKMARK_COUNT) {
                    char *space = val;
                    while (*space && !isspace((unsigned char)*space))
                        space++;
                    size_t bm_byte = 0, bm_rowoff = 0;
                    if (*space) {
                        *space = '\0';
                        char *rest = trim_whitespace(space + 1);
                        if (parse_size_base(val, 0, &bm_byte) &&
                            parse_size_base(rest, 0, &bm_rowoff)) {
                            saved_bm[m].slots[slot] = (editorBookmark){
                                .cur_byte = bm_byte,
                                .rowoff = bm_rowoff,
                                .valid = 1,
                            };
                        }
                    } else if (parse_size_base(val, 0, &bm_byte)) {
                        saved_bm[m].slots[slot] = (editorBookmark){
                            .cur_byte = bm_byte,
                            .rowoff = 0,
                            .valid = 1,
                        };
                    }
                }
            }
        }
    }
    fclose(fp);

    if (file_path[0]) {
        if (!global_cfg.fp || !global_cfg.filename ||
            strcmp(global_cfg.filename, file_path) != 0) {
            if (!open_file(file_path)) {
                editor_set_status_message("Cannot open session file '%s': %s",
                                          file_path, strerror(errno));
                return 0;
            }
        }
    }

    if (has_intel)
        global_cfg.intel_syntax = intel_val;
    if (has_pack_nops)
        global_cfg.pack_nops = pack_nops_val;
    if (has_pack_int3)
        global_cfg.pack_int3 = pack_int3_val;
    if (has_save_undo)
        global_cfg.save_edit_undo = save_undo_val;

    if (arch_manual && arch_id[0]) {
        size_t profile = 0;
        if (architecture_find(arch_id, &profile))
            architecture_select(profile);
    }

    if (has_mode)
        global_cfg.mode = saved_mode;
    if (has_offset) {
        size_t target = saved_offset;
        if (global_cfg.fp && target > global_cfg.num_bytes)
            target = global_cfg.num_bytes;
        global_cfg.cur_byte = target;
    }

    bookmarks_clear_all();
    for (size_t m = 0; m < BOOKMARK_MODE_COUNT; ++m) {
        for (size_t s = 0; s < BOOKMARK_COUNT; ++s) {
            if (saved_bm[m].slots[s].valid) {
                editorBookmark bm = saved_bm[m].slots[s];
                if (global_cfg.fp && bm.cur_byte > global_cfg.num_bytes)
                    bm.cur_byte = global_cfg.num_bytes;
                global_cfg.bookmarks[m].slots[s] = bm;
            }
        }
        size_t active = saved_bm[m].active;
        if (active >= 1 && active <= BOOKMARK_COUNT &&
            global_cfg.bookmarks[m].slots[active - 1].valid) {
            global_cfg.bookmarks[m].active = active;
        }
    }

    store_sav_path(path);
    switch_mode();
    editor_set_status_message("Loaded session from %s", path);
    return 1;
}

static int is_hiew_open_flag(const char *arg, editorMode *mode_out, const char **offset_out) {
    if (!arg || arg[0] != '/' || (arg[1] != 'O' && arg[1] != 'o'))
        return 0;
    editorMode mode;
    switch (arg[2]) {
        case 't': case 'T': mode = TEXT_MODE; break;
        case 'h': case 'H': mode = HEX_MODE; break;
        case 'c': case 'C': mode = DISASSEMBLER_MODE; break;
        default: return 0;
    }
    if (arg[3] != '\0' && arg[3] != '=')
        return 0;
    if (mode_out)
        *mode_out = mode;
    if (offset_out)
        *offset_out = (arg[3] == '=' && arg[4] != '\0') ? (arg + 4) : NULL;
    return 1;
}

static int is_hiew_macro_flag(const char *arg, const char **path_out) {
    if (!arg || strncasecmp(arg, "/MACRO0=", 8) != 0)
        return 0;
    if (path_out)
        *path_out = arg[8] ? (arg + 8) : NULL;
    return 1;
}

static int match_long_option(const char *arg, const char *name, const char **attached) {
    size_t len = strlen(name);
    if (strncmp(arg, name, len) != 0)
        return 0;
    if (arg[len] == '\0') {
        *attached = NULL;
        return 1;
    }
    if (arg[len] == '=') {
        *attached = arg + len + 1;
        return 1;
    }
    return 0;
}

int config_is_viewer_flag(const char *arg) {
    if (!arg || !arg[0])
        return 0;
    if (is_hiew_open_flag(arg, NULL, NULL) || is_hiew_macro_flag(arg, NULL))
        return 1;
    const char *attached = NULL;
    return match_long_option(arg, "--mode", &attached) ||
           match_long_option(arg, "--offset", &attached) ||
           match_long_option(arg, "--arch", &attached) ||
           !strcmp(arg, "--mz") ||
           match_long_option(arg, "--ini", &attached) ||
           match_long_option(arg, "--sav", &attached) ||
           match_long_option(arg, "--macro", &attached);
}

int config_parse_viewer_args(int argc, char *argv[], viewerStartupOptions *out,
                             char *error, size_t error_size) {
    if (!out)
        return 0;
    *out = (viewerStartupOptions){0};
    int positional_only = 0;

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (!positional_only && !strcmp(arg, "--")) {
            positional_only = 1;
            continue;
        }
        editorMode hiew_mode = TEXT_MODE;
        const char *hiew_offset = NULL;
        if (!positional_only && is_hiew_open_flag(arg, &hiew_mode, &hiew_offset)) {
            out->has_mode = 1;
            out->mode = hiew_mode;
            if (hiew_offset)
                out->offset = hiew_offset;
            continue;
        }
        const char *hiew_macro = NULL;
        if (!positional_only && is_hiew_macro_flag(arg, &hiew_macro)) {
            if (!hiew_macro || !hiew_macro[0]) {
                set_error(error, error_size, "/MACRO0= needs a path");
                return 0;
            }
            out->macro_path = hiew_macro;
            continue;
        }
        const char *attached = NULL;
        if (!positional_only && match_long_option(arg, "--mode", &attached)) {
            const char *val = attached ? attached : (i + 1 < argc ? argv[++i] : NULL);
            if (!val || !val[0]) {
                set_error(error, error_size, "--mode needs a value (text, hex or disasm)");
                return 0;
            }
            if (!parse_mode_value(val, &out->mode)) {
                set_error(error, error_size, "unknown mode '%s'; use text, hex or disasm", val);
                return 0;
            }
            out->has_mode = 1;
            continue;
        }
        if (!positional_only && match_long_option(arg, "--offset", &attached)) {
            const char *val = attached ? attached : (i + 1 < argc ? argv[++i] : NULL);
            if (!val || !val[0]) {
                set_error(error, error_size, "--offset needs a value");
                return 0;
            }
            out->offset = val;
            continue;
        }
        if (!positional_only && !strcmp(arg, "--mz")) {
            out->prefer_mz = 1;
            continue;
        }
        if (!positional_only && match_long_option(arg, "--arch", &attached)) {
            const char *val = attached ? attached : (i + 1 < argc ? argv[++i] : NULL);
            if (!val || !val[0]) {
                set_error(error, error_size, "--arch needs a value");
                return 0;
            }
            out->arch = val;
            continue;
        }
        if (!positional_only && match_long_option(arg, "--ini", &attached)) {
            const char *val = attached ? attached : (i + 1 < argc ? argv[++i] : NULL);
            if (!val || !val[0]) {
                set_error(error, error_size, "--ini needs a path");
                return 0;
            }
            out->ini_path = val;
            continue;
        }
        if (!positional_only && match_long_option(arg, "--sav", &attached)) {
            const char *val = attached ? attached : (i + 1 < argc ? argv[++i] : NULL);
            if (!val || !val[0]) {
                set_error(error, error_size, "--sav needs a path");
                return 0;
            }
            out->sav_path = val;
            continue;
        }
        if (!positional_only && match_long_option(arg, "--macro", &attached)) {
            const char *val = attached ? attached : (i + 1 < argc ? argv[++i] : NULL);
            if (!val || !val[0]) {
                set_error(error, error_size, "--macro needs a path");
                return 0;
            }
            out->macro_path = val;
            continue;
        }
        if (!positional_only && arg[0] == '-') {
            set_error(error, error_size, "unknown viewer option '%s'", arg);
            return 0;
        }
        if (out->file_path) {
            set_error(error, error_size, "unexpected extra argument '%s'", arg);
            return 0;
        }
        out->file_path = arg;
    }
    return 1;
}

int config_apply_startup(const viewerStartupOptions *opts,
                         char *error, size_t error_size) {
    if (!opts)
        return 0;

    if (opts->ini_path) {
        if (!config_load_ini(opts->ini_path)) {
            set_error(error, error_size, "cannot open ini file '%s': %s",
                      opts->ini_path, strerror(errno));
            return 0;
        }
    } else {
        config_load_default_ini();
    }

    int session_loaded = 0;
    if (opts->sav_path) {
        store_sav_path(opts->sav_path);
        if (access(opts->sav_path, F_OK) == 0) {
            if (!config_load_session(opts->sav_path)) {
                set_error(error, error_size, "%s", global_cfg.statusmsg);
                return 0;
            }
            session_loaded = 1;
        } else if (!opts->file_path) {
            set_error(error, error_size, "cannot open session '%s': %s",
                      opts->sav_path, strerror(errno));
            return 0;
        }
    }

    if (opts->file_path) {
        if (!global_cfg.fp || !global_cfg.filename ||
            strcmp(global_cfg.filename, opts->file_path) != 0) {
            if (!open_file(opts->file_path)) {
                set_error(error, error_size, "cannot open '%s': %s", opts->file_path,
                          errno == EINVAL ? "Not a regular file or block device" : strerror(errno));
                return 0;
            }
        }
    }

    if (opts->prefer_mz) {
        const binaryInfo *info = architecture_binary_info();
        if (!info || info->format != BINARY_FORMAT_MZ) {
            if (!architecture_toggle_mz_header()) {
                set_error(error, error_size, "%s", global_cfg.statusmsg);
                return 0;
            }
        }
    }

    if (opts->arch) {
        size_t profile = 0;
        if (!architecture_find(opts->arch, &profile)) {
            set_error(error, error_size, "unknown architecture '%s'", opts->arch);
            return 0;
        }
        architecture_select(profile);
    }

    if (opts->has_mode) {
        if (opts->offset) {
            global_cfg.mode = opts->mode;
            switch_mode();
        } else {
            editor_change_mode(opts->mode);
        }
    } else if (!session_loaded && opts->file_path) {
        editor_change_mode(global_cfg.mode);
    }

    if (opts->offset) {
        if (!editor_goto(opts->offset, strlen(opts->offset))) {
            set_error(error, error_size, "offset '%s': %s", opts->offset,
                      global_cfg.statusmsg);
            return 0;
        }
    }

    switch_mode();
    /* Opening the file may have replaced the message. */
    if (ini_error[0])
        editor_set_status_message("%s", ini_error);

    if (opts->macro_path) {
        if (!macros_load_file(0, opts->macro_path)) {
            set_error(error, error_size, "cannot load macro '%s': %s", opts->macro_path,
                      global_cfg.statusmsg[0] ? global_cfg.statusmsg : "invalid macro file");
            return 0;
        }
        if (!macros_play(0)) {
            set_error(error, error_size, "cannot start macro '%s': %s", opts->macro_path,
                      global_cfg.statusmsg[0] ? global_cfg.statusmsg : "empty macro");
            return 0;
        }
    }
    return 1;
}
