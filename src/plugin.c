#include "lhiew/types.h"
#include "lhiew/plugin.h"
#include "lhiew/addressing.h"
#include "lhiew/architecture.h"
#include "lhiew/binary.h"
#include "lhiew/block.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define HEMKEY_PREFIX_MAX 128

typedef struct loadedPlugin {
    pluginEntry pub;
    char       *path_buf;
    char       *filename_buf;
    char       *name_buf;
    char       *desc_buf;
    void       *handle;
    int       (*run)(const lhiewPluginHost *host);
} loadedPlugin;

typedef struct hemKeyBinding {
    char key;
    char prefix[HEMKEY_PREFIX_MAX];
} hemKeyBinding;

static loadedPlugin  *loaded;
static size_t         loaded_count;
static size_t         loaded_capacity;
static int            plugins_scanned;

static hemKeyBinding *hemkeys;
static size_t         hemkey_count;
static size_t         hemkey_capacity;

static int            atexit_registered;

/* Active callback state during plugin run(). */
static int            exec_preview_mode;
static int            exec_status_set;
static char           exec_status_msg[256];

/* --- File-type mask helpers --- */

uint32_t plugin_current_file_mask(void) {
    const binaryInfo *info = architecture_binary_info();
    if (!info || info->status == BINARY_RAW ||
        info->status == BINARY_MALFORMED || info->status == BINARY_ARCHIVE)
        return LHIEW_PLUGIN_MASK_RAW;
    switch (info->format) {
        case BINARY_FORMAT_ELF:       return LHIEW_PLUGIN_MASK_ELF;
        case BINARY_FORMAT_PE:        return LHIEW_PLUGIN_MASK_PE;
        case BINARY_FORMAT_TE:        return LHIEW_PLUGIN_MASK_TE;
        case BINARY_FORMAT_MACHO:
        case BINARY_FORMAT_MACHO_FAT: return LHIEW_PLUGIN_MASK_MACHO;
        case BINARY_FORMAT_MZ:        return LHIEW_PLUGIN_MASK_MZ;
        case BINARY_FORMAT_NE:        return LHIEW_PLUGIN_MASK_NE;
        case BINARY_FORMAT_LE:        return LHIEW_PLUGIN_MASK_LE;
        case BINARY_FORMAT_LX:        return LHIEW_PLUGIN_MASK_LX;
        case BINARY_FORMAT_NLM:       return LHIEW_PLUGIN_MASK_NLM;
        case BINARY_FORMAT_RAW:
        default:                      return LHIEW_PLUGIN_MASK_RAW;
    }
}

const char *plugin_mask_name(uint32_t mask) {
    switch (mask) {
        case LHIEW_PLUGIN_MASK_ELF:   return "ELF";
        case LHIEW_PLUGIN_MASK_PE:    return "PE";
        case LHIEW_PLUGIN_MASK_TE:    return "TE";
        case LHIEW_PLUGIN_MASK_MACHO: return "Mach-O";
        case LHIEW_PLUGIN_MASK_MZ:    return "MZ";
        case LHIEW_PLUGIN_MASK_NE:    return "NE";
        case LHIEW_PLUGIN_MASK_LE:    return "LE";
        case LHIEW_PLUGIN_MASK_LX:    return "LX";
        case LHIEW_PLUGIN_MASK_NLM:   return "NLM";
        case LHIEW_PLUGIN_MASK_RAW:
        default:                      return "Raw";
    }
}

int plugin_is_compatible(const pluginEntry *entry, uint32_t file_mask) {
    return entry && (entry->file_mask & file_mask) != 0;
}

/* --- Host callbacks exposed to plugins --- */

static int host_read_bytes(size_t offset, void *buf, size_t len) {
    if (!len)
        return offset <= global_cfg.num_bytes ? 1 : 0;
    if (!buf)
        return 0;
    return file_read(offset, buf, len);
}

static int host_stage_patch(size_t offset, const uint8_t *bytes, size_t len) {
    if (!len)
        return offset <= global_cfg.num_bytes ? 1 : 0;
    if (!bytes)
        return 0;
    if (!global_cfg.editing) {
        if (!(exec_preview_mode ? hex_edit_preview() : hex_edit_begin()))
            return 0;
    }
    hexPatch patch = {
        .offset = offset,
        .bytes = bytes,
        .length = len,
    };
    return hex_edit_patch(&patch, 1);
}

static void host_set_status(const char *msg) {
    const char *text = msg ? msg : "";
    exec_status_set = 1;
    snprintf(exec_status_msg, sizeof(exec_status_msg), "%s", text);
    editor_set_status_message("%s", text);
}

static int host_goto_offset(size_t offset) {
    if (offset > global_cfg.num_bytes)
        return 0;
    if (offset != global_cfg.cur_byte)
        addressing_jump_push(global_cfg.cur_byte);
    global_cfg.cur_byte = offset;
    switch_mode();
    return 1;
}

static lhiewPluginHost build_host_context(void) {
    uint64_t local_addr = (uint64_t)global_cfg.cur_byte;
    (void)addressing_offset_to_local(global_cfg.cur_byte, &local_addr);
    size_t bstart = 0;
    size_t bend = 0;
    int block_active = block_bounds(&bstart, &bend);
    return (lhiewPluginHost){
        .read_bytes = host_read_bytes,
        .stage_patch = host_stage_patch,
        .set_status = host_set_status,
        .goto_offset = host_goto_offset,
        .filename = global_cfg.filename,
        .file_size = global_cfg.num_bytes,
        .cur_byte = global_cfg.cur_byte,
        .local_address = local_addr,
        .block_active = block_active,
        .block_start = block_active ? bstart : 0,
        .block_end = block_active ? bend : 0,
        .file_mask = plugin_current_file_mask(),
    };
}

static int handle_file_reload(void) {
    if (!global_cfg.editing && global_cfg.filename && global_cfg.fp) {
        struct stat disk, open_st;
        if (stat(global_cfg.filename, &disk) == 0 &&
            fstat(fileno(global_cfg.fp), &open_st) == 0 &&
            S_ISREG(disk.st_mode) &&
            (disk.st_dev != open_st.st_dev || disk.st_ino != open_st.st_ino)) {
            FILE *reopened = fopen(global_cfg.filename, "rb");
            if (reopened) {
                fclose(global_cfg.fp);
                global_cfg.fp = reopened;
            }
        }
    }
    if (!reload_file_in_editor())
        return 0;
    file_refresh();
    int manual = global_cfg.architecture_manual;
    architectureSpec spec = {
        global_cfg.architecture,
        global_cfg.disassembler_mode,
        global_cfg.big_endian,
    };
    architecture_detect_file();
    if (manual) {
        global_cfg.architecture = spec.id;
        global_cfg.disassembler_mode = spec.x86_mode;
        global_cfg.big_endian = spec.big_endian;
        global_cfg.architecture_manual = 1;
    }
    global_cfg.disasm_sync_active = 0;
    switch_mode();
    return 1;
}

/* --- Dynamic loader validation --- */

static int open_and_validate_so(const char *path, void **out_handle,
                                const lhiewPluginInfo **out_info,
                                char *error, size_t error_size) {
    if (!path || !path[0]) {
        if (error && error_size)
            snprintf(error, error_size, "missing plugin path");
        return 0;
    }
    (void)dlerror();
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char *err = dlerror();
        if (error && error_size)
            snprintf(error, error_size, "cannot load '%s': %s",
                     path, err ? err : "dlopen failed");
        return 0;
    }

    (void)dlerror();
    void *sym = dlsym(handle, LHIEW_PLUGIN_SYMBOL);
    const char *sym_err = dlerror();
    if (sym_err || !sym) {
        if (error && error_size)
            snprintf(error, error_size, "missing symbol '%s' in '%s'",
                     LHIEW_PLUGIN_SYMBOL, path);
        dlclose(handle);
        return 0;
    }

    lhiewPluginInfoFn info_fn = NULL;
    if (sizeof(info_fn) != sizeof(sym)) {
        if (error && error_size)
            snprintf(error, error_size, "unsupported function pointer size");
        dlclose(handle);
        return 0;
    }
    memcpy(&info_fn, &sym, sizeof(info_fn));

    const lhiewPluginInfo *info = info_fn();
    if (!info) {
        if (error && error_size)
            snprintf(error, error_size, "plugin '%s' returned NULL descriptor", path);
        dlclose(handle);
        return 0;
    }
    if (info->abi_version != LHIEW_PLUGIN_ABI_VERSION) {
        if (error && error_size)
            snprintf(error, error_size,
                     "plugin '%s' ABI mismatch: got %u, expected %u",
                     path, info->abi_version, LHIEW_PLUGIN_ABI_VERSION);
        dlclose(handle);
        return 0;
    }
    if (!info->name || !info->name[0] || !info->run) {
        if (error && error_size)
            snprintf(error, error_size, "plugin '%s' has incomplete descriptor", path);
        dlclose(handle);
        return 0;
    }

    *out_handle = handle;
    *out_info = info;
    return 1;
}

/* --- hemkeys.ini parsing and prefix matching --- */

static char *trim_ascii(char *s) {
    while (*s && isspace((unsigned char)*s))
        s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1]))
        s[--len] = '\0';
    return s;
}

static int is_hemkeys_header(const char *s) {
    size_t len = strlen(s);
    if (len < 2 || s[0] != '[' || s[len - 1] != ']')
        return 0;
    const char *p = s + 1;
    const char *end = s + len - 1;
    while (p < end && isspace((unsigned char)*p))
        p++;
    while (end > p && isspace((unsigned char)end[-1]))
        end--;
    if ((size_t)(end - p) < 7 || strncasecmp(p, "HemKeys", 7) != 0)
        return 0;
    p += 7;
    if (p >= end || !isspace((unsigned char)*p))
        return 0;
    while (p < end && isspace((unsigned char)*p))
        p++;
    return (size_t)(end - p) == 4 && memcmp(p, "7.45", 4) == 0;
}

static int matches_plugin_prefix(const pluginEntry *entry, const char *prefix) {
    size_t len = strlen(prefix);
    if (!len)
        return 0;
    if (entry->filename && strncasecmp(entry->filename, prefix, len) == 0)
        return 1;
    if (entry->name && strncasecmp(entry->name, prefix, len) == 0)
        return 1;
    return 0;
}

static void apply_hemkeys(uint32_t active_mask) {
    for (size_t i = 0; i < loaded_count; ++i)
        loaded[i].pub.hotkey = '\0';

    for (size_t b = 0; b < hemkey_count; ++b) {
        size_t match = loaded_count;
        /* Prefer a compatible plugin when multiple share a prefix. */
        for (size_t i = 0; i < loaded_count; ++i) {
            if (!loaded[i].pub.hotkey &&
                plugin_is_compatible(&loaded[i].pub, active_mask) &&
                matches_plugin_prefix(&loaded[i].pub, hemkeys[b].prefix)) {
                match = i;
                break;
            }
        }
        if (match == loaded_count) {
            for (size_t i = 0; i < loaded_count; ++i) {
                if (!loaded[i].pub.hotkey &&
                    matches_plugin_prefix(&loaded[i].pub, hemkeys[b].prefix)) {
                    match = i;
                    break;
                }
            }
        }
        if (match < loaded_count)
            loaded[match].pub.hotkey = hemkeys[b].key;
    }
}

void plugin_clear_hemkeys(void) {
    free(hemkeys);
    hemkeys = NULL;
    hemkey_count = 0;
    hemkey_capacity = 0;
    for (size_t i = 0; i < loaded_count; ++i)
        loaded[i].pub.hotkey = '\0';
}

size_t plugin_hemkey_count(void) {
    return hemkey_count;
}

static int upsert_binding(hemKeyBinding **list, size_t *count, size_t *cap,
                          char key, const char *prefix) {
    for (size_t i = 0; i < *count; ++i) {
        if ((*list)[i].key == key) {
            snprintf((*list)[i].prefix, sizeof((*list)[i].prefix), "%s", prefix);
            return 1;
        }
    }
    if (*count == *cap) {
        size_t next_cap = *cap ? *cap * 2 : 16;
        if (next_cap < *cap || next_cap > SIZE_MAX / sizeof(**list))
            return 0;
        hemKeyBinding *grown = realloc(*list, next_cap * sizeof(*grown));
        if (!grown)
            return 0;
        *list = grown;
        *cap = next_cap;
    }
    (*list)[*count].key = key;
    snprintf((*list)[*count].prefix, sizeof((*list)[*count].prefix), "%s", prefix);
    (*count)++;
    return 1;
}

int plugin_load_hemkeys(const char *path) {
    if (!path || !path[0])
        return 0;
    FILE *fp = fopen(path, "r");
    if (!fp)
        return 0;

    hemKeyBinding *parsed = NULL;
    size_t parsed_count = 0;
    size_t parsed_cap = 0;
    int found_header = 0;
    int in_section = 0;
    int ok = 1;

    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        char *s = trim_ascii(line);
        if (!s[0] || s[0] == ';')
            continue;
        if (s[0] == '[') {
            if (is_hemkeys_header(s)) {
                found_header = 1;
                in_section = 1;
            } else {
                in_section = 0;
            }
            continue;
        }
        if (!in_section)
            continue;
        char *semi = strchr(s, ';');
        if (semi) {
            *semi = '\0';
            s = trim_ascii(s);
        }
        char *colon = strchr(s, ':');
        if (!colon)
            continue;
        *colon = '\0';
        char *key_part = trim_ascii(s);
        char *prefix = trim_ascii(colon + 1);
        if (strlen(key_part) != 1 || !prefix[0])
            continue;
        unsigned char raw_key = (unsigned char)key_part[0];
        if (raw_key <= 0x20 || raw_key >= 0x7f)
            continue;
        char norm_key = (char)tolower(raw_key);
        if (!upsert_binding(&parsed, &parsed_count, &parsed_cap, norm_key, prefix)) {
            ok = 0;
            break;
        }
    }
    fclose(fp);

    if (!ok || !found_header) {
        free(parsed);
        return 0;
    }

    free(hemkeys);
    hemkeys = parsed;
    hemkey_count = parsed_count;
    hemkey_capacity = parsed_cap;
    apply_hemkeys(plugin_current_file_mask());
    return 1;
}

int plugin_find_by_hotkey(int key, uint32_t file_mask, size_t *out_index) {
    if (key <= 0x20 || key >= 0x7f)
        return 0;
    char norm = (char)tolower((unsigned char)key);

    /* First check assigned compatible plugin. */
    for (size_t i = 0; i < loaded_count; ++i) {
        if (loaded[i].pub.hotkey == norm &&
            plugin_is_compatible(&loaded[i].pub, file_mask)) {
            if (out_index)
                *out_index = i;
            return 1;
        }
    }
    /* Next check assigned incompatible plugin so the user gets a clear message. */
    for (size_t i = 0; i < loaded_count; ++i) {
        if (loaded[i].pub.hotkey == norm) {
            if (out_index)
                *out_index = i;
            return 1;
        }
    }
    /* Fall back to direct hemkeys table lookup if multiple hotkeys share a plugin. */
    for (size_t b = 0; b < hemkey_count; ++b) {
        if (hemkeys[b].key != norm)
            continue;
        for (size_t i = 0; i < loaded_count; ++i) {
            if (plugin_is_compatible(&loaded[i].pub, file_mask) &&
                matches_plugin_prefix(&loaded[i].pub, hemkeys[b].prefix)) {
                if (out_index)
                    *out_index = i;
                return 1;
            }
        }
        for (size_t i = 0; i < loaded_count; ++i) {
            if (matches_plugin_prefix(&loaded[i].pub, hemkeys[b].prefix)) {
                if (out_index)
                    *out_index = i;
                return 1;
            }
        }
    }
    return 0;
}

/* --- Registry management & directory scanning --- */

static void unload_plugins_only(void) {
    for (size_t i = 0; i < loaded_count; ++i) {
        free(loaded[i].path_buf);
        free(loaded[i].filename_buf);
        free(loaded[i].name_buf);
        free(loaded[i].desc_buf);
        if (loaded[i].handle)
            dlclose(loaded[i].handle);
    }
    free(loaded);
    loaded = NULL;
    loaded_count = 0;
    loaded_capacity = 0;
}

void plugin_unload_all(void) {
    unload_plugins_only();
    plugin_clear_hemkeys();
    plugins_scanned = 0;
}

static int register_plugin(const char *path, const char *filename,
                           void *handle, const lhiewPluginInfo *info) {
    if (loaded_count == loaded_capacity) {
        size_t next_cap = loaded_capacity ? loaded_capacity * 2 : 8;
        if (next_cap < loaded_capacity || next_cap > SIZE_MAX / sizeof(*loaded))
            return 0;
        loadedPlugin *grown = realloc(loaded, next_cap * sizeof(*grown));
        if (!grown)
            return 0;
        loaded = grown;
        loaded_capacity = next_cap;
    }

    char *path_copy = strdup(path);
    char *file_copy = strdup(filename);
    char *name_copy = strdup(info->name);
    char *desc_copy = strdup(info->description ? info->description : "");
    if (!path_copy || !file_copy || !name_copy || !desc_copy) {
        free(path_copy);
        free(file_copy);
        free(name_copy);
        free(desc_copy);
        return 0;
    }

    loadedPlugin *slot = &loaded[loaded_count++];
    *slot = (loadedPlugin){
        .pub = {
            .path = path_copy,
            .filename = file_copy,
            .name = name_copy,
            .description = desc_copy,
            .file_mask = info->file_mask,
            .hotkey = '\0',
        },
        .path_buf = path_copy,
        .filename_buf = file_copy,
        .name_buf = name_copy,
        .desc_buf = desc_copy,
        .handle = handle,
        .run = info->run,
    };
    if (!atexit_registered) {
        atexit(plugin_unload_all);
        atexit_registered = 1;
    }
    return 1;
}

static int compare_strings(const void *a, const void *b) {
    const char *const *sa = a;
    const char *const *sb = b;
    return strcmp(*sa, *sb);
}

static int has_so_suffix(const char *name) {
    size_t len = strlen(name);
    return len > 3 && strcmp(name + len - 3, ".so") == 0;
}

/* The XDG specification says to ignore a relative path, which would also lead
   back to the current directory. */
static const char *config_home(void) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    return xdg && xdg[0] == '/' ? xdg : NULL;
}

static int is_directory(const char *path) {
    struct stat st;
    return path && path[0] && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Opening the menu runs the constructors of every plugin found, so look only in
   directories the user chose, never in the one LHiew happens to start in. */
static const char *resolve_default_dir(char *buf, size_t buf_size) {
    const char *env_dir = getenv("LHIEW_PLUGIN_DIR");
    if (env_dir && env_dir[0])
        return env_dir;
    const char *xdg = config_home();
    if (xdg) {
        int written = snprintf(buf, buf_size, "%s/lhiew/plugins", xdg);
        if (written > 0 && (size_t)written < buf_size && is_directory(buf))
            return buf;
    } else {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            int written = snprintf(buf, buf_size, "%s/.config/lhiew/plugins", home);
            if (written > 0 && (size_t)written < buf_size && is_directory(buf))
                return buf;
        }
    }
    return NULL;
}

static void try_load_default_hemkeys(const char *scanned_dir, int explicit_dir) {
    char path[1024];
    if (scanned_dir && scanned_dir[0]) {
        int written = snprintf(path, sizeof(path), "%s/hemkeys.ini", scanned_dir);
        if (written > 0 && (size_t)written < sizeof(path) && plugin_load_hemkeys(path))
            return;
    }
    if (explicit_dir)
        return;
    const char *xdg = config_home();
    if (xdg) {
        int written = snprintf(path, sizeof(path), "%s/lhiew/hemkeys.ini", xdg);
        if (written > 0 && (size_t)written < sizeof(path))
            (void)plugin_load_hemkeys(path);
    } else {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            int written = snprintf(path, sizeof(path), "%s/.config/lhiew/hemkeys.ini", home);
            if (written > 0 && (size_t)written < sizeof(path))
                (void)plugin_load_hemkeys(path);
        }
    }
}

size_t plugin_scan_dir(const char *dir) {
    unload_plugins_only();
    plugins_scanned = 1;

    int explicit_dir = dir && dir[0];
    char resolved_buf[1024];
    const char *target = explicit_dir ? dir : resolve_default_dir(resolved_buf, sizeof(resolved_buf));
    if (!target) {
        try_load_default_hemkeys(NULL, explicit_dir);
        return 0;
    }

    DIR *dp = opendir(target);
    if (!dp) {
        try_load_default_hemkeys(target, explicit_dir);
        return 0;
    }

    char **names = NULL;
    size_t name_count = 0;
    size_t name_cap = 0;

    struct dirent *ent;
    while ((ent = readdir(dp)) != NULL) {
        if (!has_so_suffix(ent->d_name))
            continue;
        size_t full_len = strlen(target) + 1 + strlen(ent->d_name) + 1;
        char *full = malloc(full_len);
        if (!full)
            continue;
        snprintf(full, full_len, "%s/%s", target, ent->d_name);
        struct stat st;
        int regular = stat(full, &st) == 0 && S_ISREG(st.st_mode);
        free(full);
        if (!regular)
            continue;

        if (name_count == name_cap) {
            size_t next_cap = name_cap ? name_cap * 2 : 16;
            if (next_cap < name_cap || next_cap > SIZE_MAX / sizeof(*names))
                break;
            char **grown = realloc(names, next_cap * sizeof(*grown));
            if (!grown)
                break;
            names = grown;
            name_cap = next_cap;
        }
        char *copy = strdup(ent->d_name);
        if (!copy)
            break;
        names[name_count++] = copy;
    }
    closedir(dp);

    if (name_count > 1)
        qsort(names, name_count, sizeof(*names), compare_strings);

    for (size_t i = 0; i < name_count; ++i) {
        size_t full_len = strlen(target) + 1 + strlen(names[i]) + 1;
        char *full = malloc(full_len);
        if (full) {
            snprintf(full, full_len, "%s/%s", target, names[i]);
            void *handle = NULL;
            const lhiewPluginInfo *info = NULL;
            if (open_and_validate_so(full, &handle, &info, NULL, 0)) {
                if (!register_plugin(full, names[i], handle, info))
                    dlclose(handle);
            }
            free(full);
        }
        free(names[i]);
    }
    free(names);

    try_load_default_hemkeys(target, explicit_dir);
    apply_hemkeys(plugin_current_file_mask());
    return loaded_count;
}

size_t plugin_count(void) {
    return loaded_count;
}

size_t plugin_compatible_count(uint32_t file_mask) {
    size_t count = 0;
    for (size_t i = 0; i < loaded_count; ++i) {
        if (plugin_is_compatible(&loaded[i].pub, file_mask))
            count++;
    }
    return count;
}

const pluginEntry *plugin_get(size_t idx) {
    return idx < loaded_count ? &loaded[idx].pub : NULL;
}

/* --- Execution --- */

static int execute_plugin_fn(const char *name, const char *description,
                             uint32_t file_mask,
                             int (*run_fn)(const lhiewPluginHost *),
                             int preview, pluginRunResult *out) {
    pluginRunResult local = {0};
    snprintf(local.name, sizeof(local.name), "%s", name ? name : "");
    snprintf(local.description, sizeof(local.description), "%s",
             description ? description : "");
    local.code = LHIEW_PLUGIN_ERROR;

    uint32_t active_mask = plugin_current_file_mask();
    if ((file_mask & active_mask) == 0) {
        snprintf(local.error, sizeof(local.error),
                 "Plugin '%s' does not support %s files",
                 local.name, plugin_mask_name(active_mask));
        editor_set_status_message("%s", local.error);
        if (out)
            *out = local;
        return LHIEW_PLUGIN_ERROR;
    }

    lhiewPluginHost host = build_host_context();
    exec_preview_mode = preview;
    exec_status_set = 0;
    exec_status_msg[0] = '\0';

    int rc = run_fn(&host);

    exec_preview_mode = 0;
    local.code = rc;
    local.changed = hex_edit_dirty_count();
    local.cur_byte = global_cfg.cur_byte;
    if (exec_status_set)
        snprintf(local.status, sizeof(local.status), "%s", exec_status_msg);

    if (rc == LHIEW_PLUGIN_RELOAD) {
        if (!handle_file_reload()) {
            snprintf(local.error, sizeof(local.error),
                     "Plugin reload failed: %s", strerror(errno));
            editor_set_status_message("%s", local.error);
            local.code = LHIEW_PLUGIN_ERROR;
            if (out)
                *out = local;
            return LHIEW_PLUGIN_ERROR;
        }
        local.reloaded = 1;
        local.cur_byte = global_cfg.cur_byte;
        if (!exec_status_set)
            editor_set_status_message("Plugin '%s' reloaded file", local.name);
    } else if (rc == LHIEW_PLUGIN_OK) {
        if (!exec_status_set) {
            if (local.changed) {
                editor_set_status_message("Plugin '%s' staged %zu byte%s",
                                          local.name, local.changed,
                                          local.changed == 1 ? "" : "s");
            } else {
                editor_set_status_message("Plugin '%s' completed", local.name);
            }
        }
    } else {
        if (exec_status_set) {
            snprintf(local.error, sizeof(local.error), "%s", exec_status_msg);
        } else {
            snprintf(local.error, sizeof(local.error), "Plugin '%s' failed", local.name);
            editor_set_status_message("%s", local.error);
        }
        local.code = LHIEW_PLUGIN_ERROR;
    }

    if (out)
        *out = local;
    return local.code;
}

int plugin_run(size_t idx, pluginRunResult *result) {
    if (idx >= loaded_count) {
        if (result) {
            *result = (pluginRunResult){.code = LHIEW_PLUGIN_ERROR};
            snprintf(result->error, sizeof(result->error), "Invalid plugin index");
        }
        return LHIEW_PLUGIN_ERROR;
    }
    const loadedPlugin *slot = &loaded[idx];
    return execute_plugin_fn(slot->pub.name, slot->pub.description,
                             slot->pub.file_mask, slot->run, 0, result);
}

int plugin_run_file(const char *path, int preview, pluginRunResult *result) {
    pluginRunResult local = {.code = LHIEW_PLUGIN_ERROR};
    void *handle = NULL;
    const lhiewPluginInfo *info = NULL;
    if (!open_and_validate_so(path, &handle, &info,
                              local.error, sizeof(local.error))) {
        if (result)
            *result = local;
        return 0;
    }

    int rc = execute_plugin_fn(info->name, info->description, info->file_mask,
                               info->run, preview, &local);
    dlclose(handle);

    if (result)
        *result = local;
    return rc == LHIEW_PLUGIN_OK || rc == LHIEW_PLUGIN_RELOAD;
}

/* --- Interactive F11 Plugin Menu --- */

void plugin_menu_open(void) {
    if (!plugins_scanned)
        plugin_scan_dir(NULL);
    uint32_t mask = plugin_current_file_mask();
    apply_hemkeys(mask);
    global_cfg.plugin_menu = 1;
    global_cfg.statusmsg[0] = '\0';

    /* Default selection to first compatible plugin, or 0 if none. */
    size_t first_compat = loaded_count;
    for (size_t i = 0; i < loaded_count; ++i) {
        if (plugin_is_compatible(&loaded[i].pub, mask)) {
            first_compat = i;
            break;
        }
    }
    global_cfg.plugin_choice = first_compat < loaded_count ? first_compat : 0;
}

void plugin_menu_close(void) {
    global_cfg.plugin_menu = 0;
}

static void menu_execute_choice(size_t choice) {
    if (choice >= loaded_count)
        return;
    uint32_t mask = plugin_current_file_mask();
    if (!plugin_is_compatible(&loaded[choice].pub, mask)) {
        editor_set_status_message("Plugin '%s' does not support %s files",
                                  loaded[choice].pub.name,
                                  plugin_mask_name(mask));
        return;
    }
    global_cfg.plugin_menu = 0;
    (void)plugin_run(choice, NULL);
}

void plugin_menu_keypress(int key) {
    if (key == '\x1b' || key == F11_KEY) {
        plugin_menu_close();
        return;
    }
    if (key == '\r' || key == '\n') {
        if (loaded_count && global_cfg.plugin_choice < loaded_count)
            menu_execute_choice(global_cfg.plugin_choice);
        return;
    }
    /* Single-key hemkeys.ini shortcuts take priority over j/k navigation. */
    if (key > 0x20 && key < 0x7f) {
        size_t target = 0;
        if (plugin_find_by_hotkey(key, plugin_current_file_mask(), &target)) {
            global_cfg.plugin_choice = target;
            menu_execute_choice(target);
            return;
        }
    }
    global_cfg.plugin_choice = editor_menu_choice(global_cfg.plugin_choice,
                                                  loaded_count, key);
}

static void append_sanitized(append_buffer *ab, const char *text, size_t width) {
    size_t length = strlen(text);
    for (size_t i = 0; i < length && i < width; ++i) {
        unsigned char byte = (unsigned char)text[i];
        char cell = (byte >= 32 && byte < 127) ? (char)byte : '?';
        if (i + 1 == width && length > width)
            cell = '~';
        append_to_buffer(ab, &cell, 1);
    }
}

void plugin_menu_draw(append_buffer *ab) {
    size_t count = loaded_count;
    size_t visible = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t choice = global_cfg.plugin_choice;
    if (count && choice >= count)
        choice = count - 1;
    size_t first = choice / visible * visible;
    uint32_t mask = plugin_current_file_mask();
    size_t compat_count = plugin_compatible_count(mask);

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            char title[160];
            if (!count) {
                snprintf(title, sizeof(title), "Plugins 0 | %s",
                         plugin_mask_name(mask));
            } else if (global_cfg.screencols >= 48) {
                snprintf(title, sizeof(title), "Plugins %zu/%zu (%zu active) | %s",
                         choice + 1, count, compat_count, plugin_mask_name(mask));
            } else {
                snprintf(title, sizeof(title), "Plugins %zu/%zu", choice + 1, count);
            }
            append_sanitized(ab, title, global_cfg.screencols);
        } else if (!count && y == 1) {
            append_sanitized(ab,
                             "  No plugins loaded (use ~/.config/lhiew/plugins or LHIEW_PLUGIN_DIR)",
                             global_cfg.screencols);
        } else if (first + y - 1 < count) {
            size_t idx = first + y - 1;
            const pluginEntry *entry = &loaded[idx].pub;
            int compat = plugin_is_compatible(entry, mask);
            char hk = entry->hotkey ? entry->hotkey : ' ';
            char line[512];
            if (entry->description && entry->description[0]) {
                snprintf(line, sizeof(line), "%c[%c] %c %s%s - %s",
                         idx == choice ? '>' : ' ',
                         hk,
                         compat ? '*' : '-',
                         entry->name,
                         compat ? "" : " (N/A)",
                         entry->description);
            } else {
                snprintf(line, sizeof(line), "%c[%c] %c %s%s",
                         idx == choice ? '>' : ' ',
                         hk,
                         compat ? '*' : '-',
                         entry->name,
                         compat ? "" : " (N/A)");
            }
            if (idx == choice)
                append_to_buffer(ab, "\x1b[7m", 4);
            append_sanitized(ab, line, global_cfg.screencols);
            if (idx == choice)
                append_to_buffer(ab, "\x1b[m", 3);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

const char *plugin_menu_message(void) {
    return global_cfg.screencols < 52
        ? "Enter/key run | Esc close"
        : "Up/Down j/k | Enter or hotkey run | Esc/F11 close | ^Q quit";
}
