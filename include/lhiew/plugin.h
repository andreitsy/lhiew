#pragma once

#include "lhiew/append_buffer.h"

#include <stddef.h>
#include <stdint.h>

#define LHIEW_PLUGIN_ABI_VERSION 1u
#define LHIEW_PLUGIN_SYMBOL      "lhiew_plugin_info"

#if defined(__GNUC__) || defined(__clang__)
#define LHIEW_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#define LHIEW_PLUGIN_EXPORT
#endif

/* File-type capability mask (equivalent to Hiew HEM_FLAG_FILEMASK). */
#define LHIEW_PLUGIN_MASK_RAW   (UINT32_C(1) << 0)
#define LHIEW_PLUGIN_MASK_ELF   (UINT32_C(1) << 1)
#define LHIEW_PLUGIN_MASK_PE    (UINT32_C(1) << 2)
#define LHIEW_PLUGIN_MASK_TE    (UINT32_C(1) << 3)
#define LHIEW_PLUGIN_MASK_MACHO (UINT32_C(1) << 4)
#define LHIEW_PLUGIN_MASK_MZ    (UINT32_C(1) << 5)
#define LHIEW_PLUGIN_MASK_NE    (UINT32_C(1) << 6)
#define LHIEW_PLUGIN_MASK_LE    (UINT32_C(1) << 7)
#define LHIEW_PLUGIN_MASK_LX    (UINT32_C(1) << 8)
#define LHIEW_PLUGIN_MASK_NLM   (UINT32_C(1) << 9)
#define LHIEW_PLUGIN_MASK_ALL   UINT32_C(0xFFFFFFFF)

/* Return codes from lhiewPluginInfo.run(). */
enum {
    LHIEW_PLUGIN_OK     = 0,
    LHIEW_PLUGIN_RELOAD = 1,
    LHIEW_PLUGIN_ERROR  = -1,
};

/* Host context and callback table passed to a plugin's run() entry point. */
typedef struct lhiewPluginHost {
    /* Read bytes through file_read() (includes pending edits). Returns 1 on success. */
    int  (*read_bytes)(size_t offset, void *buf, size_t len);
    /* Stage an in-place patch via hex_edit_begin() + hex_edit_patch(). Returns 1 on success. */
    int  (*stage_patch)(size_t offset, const uint8_t *bytes, size_t len);
    /* Set the viewer status message. */
    void (*set_status)(const char *msg);
    /* Move cur_byte through switch_mode(). Returns 1 on success. */
    int  (*goto_offset)(size_t offset);

    /* Current file, cursor, block, and address metadata (HemTableInfo). */
    const char *filename;
    size_t      file_size;
    size_t      cur_byte;
    uint64_t    local_address;
    int         block_active; /* 1 when [block_start, block_end] inclusive is active. */
    size_t      block_start;
    size_t      block_end;
    uint32_t    file_mask;
} lhiewPluginHost;

/* Plugin descriptor returned by the exported lhiew_plugin_info() symbol. */
typedef struct lhiewPluginInfo {
    uint32_t    abi_version;
    const char *name;
    const char *description;
    uint32_t    file_mask;
    int       (*run)(const lhiewPluginHost *host);
} lhiewPluginInfo;

typedef const lhiewPluginInfo *(*lhiewPluginInfoFn)(void);

/* Entry point exported by every LHiew shared-object (.so) plugin. */
LHIEW_PLUGIN_EXPORT const lhiewPluginInfo *lhiew_plugin_info(void);

/* --- Host plugin loader, hemkeys.ini registry, and F11 menu API --- */

typedef struct pluginEntry {
    const char *path;
    const char *filename;
    const char *name;
    const char *description;
    uint32_t    file_mask;
    char        hotkey; /* Case-insensitive single-key shortcut from hemkeys.ini, or '\0'. */
} pluginEntry;

typedef struct pluginRunResult {
    char   name[128];
    char   description[256];
    int    code;
    int    reloaded;
    size_t changed;
    size_t cur_byte;
    char   status[256];
    char   error[256];
} pluginRunResult;

/* Active file format mask for the currently open file. */
uint32_t    plugin_current_file_mask(void);
const char *plugin_mask_name(uint32_t mask);
int         plugin_is_compatible(const pluginEntry *entry, uint32_t file_mask);

/* Discover and load valid .so plugins from dir. When dir is NULL/empty, use
   $LHIEW_PLUGIN_DIR, else $XDG_CONFIG_HOME/lhiew/plugins (~/.config by default).
   Loading runs a plugin's constructors, so the current directory is never used.
   Automatically loads <dir>/hemkeys.ini when present. Returns loaded count. */
size_t plugin_scan_dir(const char *dir);
/* Unload all discovered plugins via dlclose() and clear hemkey bindings. */
void   plugin_unload_all(void);

size_t             plugin_count(void);
size_t             plugin_compatible_count(uint32_t file_mask);
const pluginEntry *plugin_get(size_t idx);

/* Parse Hiew 7.45 hemkeys.ini ("[HemKeys 7.45]" header, ';' comments,
   "k: plugin_prefix" bindings) and bind hotkeys to loaded plugins.
   Returns 1 on valid file, 0 on I/O error or missing header. */
int    plugin_load_hemkeys(const char *path);
void   plugin_clear_hemkeys(void);
size_t plugin_hemkey_count(void);
int    plugin_find_by_hotkey(int key, uint32_t file_mask, size_t *out_index);

/* Execute a loaded plugin by registry index.
   Returns LHIEW_PLUGIN_OK, LHIEW_PLUGIN_RELOAD, or LHIEW_PLUGIN_ERROR. */
int plugin_run(size_t idx, pluginRunResult *result);

/* Load, validate, execute, and unload a single .so plugin directly (CLI).
   When preview is nonzero, stage_patch() uses hex_edit_preview().
   Returns 1 on OK/RELOAD, 0 on load/ABI/mask/execution error. */
int plugin_run_file(const char *path, int preview, pluginRunResult *result);

/* Interactive F11 Plugin launcher menu hooks. */
void        plugin_menu_open(void);
void        plugin_menu_close(void);
void        plugin_menu_keypress(int key);
void        plugin_menu_draw(append_buffer *ab);
const char *plugin_menu_message(void);
