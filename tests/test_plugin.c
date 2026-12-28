#include "lhiew/types.h"
#include "lhiew/plugin.h"
#include "lhiew/append_buffer.h"
#include "lhiew/block.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "test_harness.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char *plain_output(const append_buffer *ab) {
    char *plain = malloc(ab->len + 1);
    size_t out = 0;
    for (size_t i = 0; i < ab->len; ++i) {
        if (ab->buffer[i] == '\x1b' && i + 1 < ab->len && ab->buffer[i + 1] == '[') {
            i += 2;
            while (i < ab->len && !(ab->buffer[i] >= '@' && ab->buffer[i] <= '~'))
                ++i;
        } else {
            plain[out++] = ab->buffer[i];
        }
    }
    plain[out] = '\0';
    return plain;
}

static int write_file_bytes(const char *path, const void *data, size_t len) {
    FILE *fp = fopen(path, "wb");
    if (!fp)
        return 0;
    int ok = (!len || fwrite(data, 1, len, fp) == len) && fclose(fp) == 0;
    return ok;
}

static void remove_if_exists(const char *path) {
    if (path)
        (void)unlink(path);
}

static void setup_plugin_dir(char *dir_tmpl) {
    ASSERT(mkdtemp(dir_tmpl) != NULL);
    char link_path[512];

    snprintf(link_path, sizeof(link_path), "%s/sample_plugin.so", dir_tmpl);
    ASSERT_EQ(symlink(LHIEW_TEST_SAMPLE_PLUGIN, link_path), 0);

    snprintf(link_path, sizeof(link_path), "%s/elf_inspector.so", dir_tmpl);
    ASSERT_EQ(symlink(LHIEW_TEST_ELF_PLUGIN, link_path), 0);

    snprintf(link_path, sizeof(link_path), "%s/bad_abi.so", dir_tmpl);
    ASSERT_EQ(symlink(LHIEW_TEST_BAD_ABI_PLUGIN, link_path), 0);

    snprintf(link_path, sizeof(link_path), "%s/no_symbol.so", dir_tmpl);
    ASSERT_EQ(symlink(LHIEW_TEST_NO_SYM_PLUGIN, link_path), 0);

    snprintf(link_path, sizeof(link_path), "%s/notes.txt", dir_tmpl);
    ASSERT(write_file_bytes(link_path, "not a plugin\n", 13));

    snprintf(link_path, sizeof(link_path), "%s/subdir.so", dir_tmpl);
    ASSERT_EQ(mkdir(link_path, 0700), 0);
}

static void cleanup_plugin_dir(const char *dir) {
    char path[512];
    const char *files[] = {
        "sample_plugin.so", "elf_inspector.so", "bad_abi.so",
        "no_symbol.so", "notes.txt", "hemkeys.ini",
    };
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
        remove_if_exists(path);
    }
    snprintf(path, sizeof(path), "%s/subdir.so", dir);
    (void)rmdir(path);
    (void)rmdir(dir);
}

static void reset_editor(void) {
    free_disassembler_buffer();
    RESET_GLOBAL_CFG();
    init_editor(24, 80);
}

static void test_discovery_abi_and_symbol_rejection(void) {
    reset_editor();

    char dir[] = "/tmp/lhiew-plugdir-XXXXXX";
    setup_plugin_dir(dir);

    /* Explicit directory scan rejects bad ABI, missing symbol, non-.so, and dirs. */
    size_t count = plugin_scan_dir(dir);
    ASSERT_EQ(count, (size_t)2);
    ASSERT_EQ(plugin_count(), (size_t)2);

    /* Sorted lexicographically by filename. */
    const pluginEntry *p0 = plugin_get(0);
    const pluginEntry *p1 = plugin_get(1);
    ASSERT(p0 != NULL && p1 != NULL);
    ASSERT(plugin_get(2) == NULL);
    ASSERT_STR_EQ(p0->filename, "elf_inspector.so");
    ASSERT_STR_EQ(p0->name, "ELF Inspector");
    ASSERT_EQ(p0->file_mask, LHIEW_PLUGIN_MASK_ELF);
    ASSERT_STR_EQ(p1->filename, "sample_plugin.so");
    ASSERT_STR_EQ(p1->name, "Sample Plugin");
    ASSERT_EQ(p1->file_mask, LHIEW_PLUGIN_MASK_ALL);

    /* Direct execution rejects ABI mismatch and missing symbol with clear errors. */
    pluginRunResult res = {0};
    ASSERT(!plugin_run_file(LHIEW_TEST_BAD_ABI_PLUGIN, 0, &res));
    ASSERT_EQ(res.code, LHIEW_PLUGIN_ERROR);
    ASSERT(strstr(res.error, "ABI mismatch") != NULL);

    ASSERT(!plugin_run_file(LHIEW_TEST_NO_SYM_PLUGIN, 0, &res));
    ASSERT_EQ(res.code, LHIEW_PLUGIN_ERROR);
    ASSERT(strstr(res.error, "missing symbol") != NULL);

    /* Default discovery respects $LHIEW_PLUGIN_DIR. */
    plugin_unload_all();
    ASSERT_EQ(plugin_count(), (size_t)0);
    ASSERT_EQ(setenv("LHIEW_PLUGIN_DIR", dir, 1), 0);
    ASSERT_EQ(plugin_scan_dir(NULL), (size_t)2);
    unsetenv("LHIEW_PLUGIN_DIR");

    /* Without it, ./plugins and ./hemkeys.ini beside a sample are ignored, also
       through a relative XDG_CONFIG_HOME; the user's own directory is not. */
    char home[] = "/tmp/lhiew-plughome-XXXXXX";
    char previous[4096], path[256], hidden[256];
    ASSERT(mkdtemp(home) != NULL);
    ASSERT(getcwd(previous, sizeof(previous)) != NULL);
    const char *old_xdg = getenv("XDG_CONFIG_HOME");
    char *saved_xdg = old_xdg ? strdup(old_xdg) : NULL;
    const char *old_home = getenv("HOME");
    char *saved_home = old_home ? strdup(old_home) : NULL;
    snprintf(path, sizeof(path), "%s/plugins", home);
    ASSERT_EQ(symlink(dir, path), 0);
    snprintf(path, sizeof(path), "%s/lhiew", home);
    ASSERT_EQ(mkdir(path, 0700), 0);
    snprintf(path, sizeof(path), "%s/lhiew/plugins", home);
    ASSERT_EQ(symlink(dir, path), 0);
    snprintf(hidden, sizeof(hidden), "%s/none", home);
    ASSERT_EQ(chdir(home), 0);
    ASSERT_EQ(setenv("HOME", hidden, 1), 0);
    ASSERT_EQ(setenv("XDG_CONFIG_HOME", hidden, 1), 0);
    size_t beside_sample = plugin_scan_dir(NULL);
    ASSERT_EQ(setenv("XDG_CONFIG_HOME", ".", 1), 0);
    size_t relative_home = plugin_scan_dir(NULL);
    ASSERT_EQ(setenv("XDG_CONFIG_HOME", home, 1), 0);
    size_t own_directory = plugin_scan_dir(NULL);
    ASSERT_EQ(chdir(previous), 0);
    if (saved_xdg)
        setenv("XDG_CONFIG_HOME", saved_xdg, 1);
    else
        unsetenv("XDG_CONFIG_HOME");
    free(saved_xdg);
    if (saved_home)
        setenv("HOME", saved_home, 1);
    else
        unsetenv("HOME");
    free(saved_home);
    unlink(path);
    snprintf(path, sizeof(path), "%s/lhiew", home);
    rmdir(path);
    snprintf(path, sizeof(path), "%s/plugins", home);
    unlink(path);
    rmdir(home);
    ASSERT_EQ(beside_sample, (size_t)0);
    ASSERT_EQ(relative_home, (size_t)0);
    ASSERT_EQ(own_directory, (size_t)2);

    /* Missing directory returns 0 cleanly. */
    ASSERT_EQ(plugin_scan_dir("/tmp/lhiew-does-not-exist-plugin-dir"), (size_t)0);
    ASSERT_EQ(plugin_count(), (size_t)0);

    plugin_unload_all();
    cleanup_plugin_dir(dir);
}

static void test_file_mask_filtering_raw_and_elf(void) {
    reset_editor();

    char dir[] = "/tmp/lhiew-plugmask-XXXXXX";
    setup_plugin_dir(dir);
    ASSERT_EQ(plugin_scan_dir(dir), (size_t)2);

    /* Raw binary file. */
    char raw_path[] = "/tmp/lhiew-plugraw-XXXXXX";
    int fd = mkstemp(raw_path);
    ASSERT(fd >= 0);
    close(fd);
    const uint8_t raw_data[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    ASSERT(write_file_bytes(raw_path, raw_data, sizeof(raw_data)));
    ASSERT(open_file(raw_path));

    uint32_t mask = plugin_current_file_mask();
    ASSERT_EQ(mask, LHIEW_PLUGIN_MASK_RAW);
    ASSERT_STR_EQ(plugin_mask_name(mask), "Raw");
    ASSERT_EQ(plugin_compatible_count(mask), (size_t)1);
    ASSERT(!plugin_is_compatible(plugin_get(0), mask)); /* ELF Inspector */
    ASSERT(plugin_is_compatible(plugin_get(1), mask));  /* Sample Plugin */

    /* Running ELF-only plugin on a raw file must be rejected. */
    pluginRunResult res = {0};
    ASSERT_EQ(plugin_run(0, &res), LHIEW_PLUGIN_ERROR);
    ASSERT(strstr(res.error, "does not support Raw") != NULL);
    ASSERT(!plugin_run_file(LHIEW_TEST_ELF_PLUGIN, 0, &res));
    ASSERT(strstr(res.error, "does not support Raw") != NULL);

    /* Open ELF64 fixture -> both plugins become compatible. */
    const char *elf_path = LHIEW_TEST_FIXTURE_DIR "/minimal_exit_x86_64.elf";
    ASSERT(open_file(elf_path));
    mask = plugin_current_file_mask();
    ASSERT_EQ(mask, LHIEW_PLUGIN_MASK_ELF);
    ASSERT_STR_EQ(plugin_mask_name(mask), "ELF");
    ASSERT_EQ(plugin_compatible_count(mask), (size_t)2);
    ASSERT(plugin_is_compatible(plugin_get(0), mask));
    ASSERT(plugin_is_compatible(plugin_get(1), mask));

    /* Inspect context at ELF entry point (0x78 -> VA 0x400078). */
    global_cfg.cur_byte = 0x78;
    switch_mode();
    ASSERT_EQ(setenv("LHIEW_SAMPLE_PLUGIN_ACTION", "inspect", 1), 0);
    ASSERT_EQ(plugin_run(0, &res), LHIEW_PLUGIN_OK);
    ASSERT(strstr(res.status, "cur=0x78") != NULL);
    ASSERT(strstr(res.status, "va=0x400078") != NULL);
    ASSERT(strstr(res.status, "mask=0x2") != NULL);
    unsetenv("LHIEW_SAMPLE_PLUGIN_ACTION");

    plugin_unload_all();
    fclose(global_cfg.fp);
    global_cfg.fp = NULL;
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    remove_if_exists(raw_path);
    cleanup_plugin_dir(dir);
}

static void test_hemkeys_ini_parsing_and_prefix_matching(void) {
    reset_editor();

    char dir[] = "/tmp/lhiew-hemkeys-XXXXXX";
    setup_plugin_dir(dir);

    /* Write a valid Hiew 7.45 hemkeys.ini with comments, CRLF, overrides, and trailing section. */
    char ini_path[512];
    snprintf(ini_path, sizeof(ini_path), "%s/hemkeys.ini", dir);
    const char *valid_ini =
        "; Leading comment\r\n"
        "\r\n"
        "[HemKeys 7.45]\r\n"
        "; Single-key bindings (case-insensitive)\r\n"
        "C: old_prefix\r\n"
        "c: Sample ; override and match plugin name prefix\r\n"
        "E : elf_insp ; match filename prefix\r\n"
        "ab: invalid_multi_char\r\n"
        ": missing_key\r\n"
        "z:   \r\n"
        "[OtherSection]\r\n"
        "x: sample\r\n";
    ASSERT(write_file_bytes(ini_path, valid_ini, strlen(valid_ini)));

    /* plugin_scan_dir automatically picks up <dir>/hemkeys.ini. */
    ASSERT_EQ(plugin_scan_dir(dir), (size_t)2);
    ASSERT_EQ(plugin_hemkey_count(), (size_t)2);
    ASSERT_EQ(plugin_get(0)->hotkey, 'e');
    ASSERT_EQ(plugin_get(1)->hotkey, 'c');

    size_t idx = 99;
    ASSERT(plugin_find_by_hotkey('c', LHIEW_PLUGIN_MASK_RAW, &idx));
    ASSERT_EQ(idx, (size_t)1);
    ASSERT(plugin_find_by_hotkey('C', LHIEW_PLUGIN_MASK_RAW, &idx));
    ASSERT_EQ(idx, (size_t)1);
    ASSERT(plugin_find_by_hotkey('E', LHIEW_PLUGIN_MASK_ELF, &idx));
    ASSERT_EQ(idx, (size_t)0);
    ASSERT(!plugin_find_by_hotkey('x', LHIEW_PLUGIN_MASK_RAW, &idx));

    /* Missing [HemKeys 7.45] header must be rejected without clobbering existing bindings. */
    char bad_ini[] = "/tmp/lhiew-badhem-XXXXXX";
    int fd = mkstemp(bad_ini);
    ASSERT(fd >= 0);
    close(fd);
    const char *bad_text = "[WrongHeader 1.0]\nc: sample\n";
    ASSERT(write_file_bytes(bad_ini, bad_text, strlen(bad_text)));
    ASSERT(!plugin_load_hemkeys(bad_ini));
    ASSERT_EQ(plugin_hemkey_count(), (size_t)2);
    ASSERT_EQ(plugin_get(1)->hotkey, 'c');

    remove_if_exists(bad_ini);
    plugin_unload_all();
    cleanup_plugin_dir(dir);
}

static void test_execution_patch_goto_block_and_reload(void) {
    reset_editor();

    char file_path[] = "/tmp/lhiew-plugfile-XXXXXX";
    int fd = mkstemp(file_path);
    ASSERT(fd >= 0);
    close(fd);
    char backup_path[512];
    snprintf(backup_path, sizeof(backup_path), "%s.backup", file_path);
    remove_if_exists(backup_path);

    uint8_t initial[16];
    for (size_t i = 0; i < sizeof(initial); ++i)
        initial[i] = (uint8_t)(0x10u + i);
    ASSERT(write_file_bytes(file_path, initial, sizeof(initial)));
    ASSERT(open_file(file_path));

    /* Compute expected FNV-1a of bytes [2..5] = {0x12, 0x13, 0x14, 0x15}. */
    uint32_t expected_hash = UINT32_C(2166136261);
    for (size_t i = 2; i <= 5; ++i) {
        expected_hash ^= initial[i];
        expected_hash *= UINT32_C(16777619);
    }
    char expected_str[64];
    snprintf(expected_str, sizeof(expected_str), "FNV1a=0x%08" PRIx32 " (4 bytes)", expected_hash);

    /* Mark block [2, 5] and run checksum + inspect. */
    global_cfg.mode = HEX_MODE;
    global_cfg.cur_byte = 2;
    switch_mode();
    ASSERT(block_toggle_mark());
    global_cfg.cur_byte = 5;
    switch_mode();
    ASSERT(block_toggle_mark());

    pluginRunResult res = {0};
    ASSERT_EQ(setenv("LHIEW_SAMPLE_PLUGIN_ACTION", "checksum", 1), 0);
    ASSERT(plugin_run_file(LHIEW_TEST_SAMPLE_PLUGIN, 0, &res));
    ASSERT_EQ(res.code, LHIEW_PLUGIN_OK);
    ASSERT_STR_EQ(res.status, expected_str);

    ASSERT_EQ(setenv("LHIEW_SAMPLE_PLUGIN_ACTION", "inspect", 1), 0);
    ASSERT(plugin_run_file(LHIEW_TEST_SAMPLE_PLUGIN, 0, &res));
    ASSERT(strstr(res.status, "blk=1:2..5") != NULL);
    block_clear();

    /* goto_offset callback moves cur_byte via switch_mode(). */
    ASSERT_EQ(setenv("LHIEW_SAMPLE_PLUGIN_ACTION", "goto", 1), 0);
    ASSERT(plugin_run_file(LHIEW_TEST_SAMPLE_PLUGIN, 0, &res));
    ASSERT_EQ(global_cfg.cur_byte, (size_t)8);
    ASSERT_EQ(res.cur_byte, (size_t)8);

    /* stage_patch callback begins edit session, creates .backup, stages 2 bytes, advances cursor. */
    ASSERT_EQ(setenv("LHIEW_SAMPLE_PLUGIN_ACTION", "patch", 1), 0);
    ASSERT(plugin_run_file(LHIEW_TEST_SAMPLE_PLUGIN, 0, &res));
    ASSERT_EQ(res.code, LHIEW_PLUGIN_OK);
    ASSERT_EQ(res.changed, (size_t)2);
    ASSERT_EQ(global_cfg.editing, 1);
    ASSERT_EQ(global_cfg.cur_byte, (size_t)10);
    ASSERT_EQ(file_byte(8), (uint8_t)(initial[8] ^ 0xffu));
    ASSERT_EQ(file_byte(9), (uint8_t)(initial[9] ^ 0xffu));
    ASSERT_EQ(access(backup_path, F_OK), 0);

    /* Save staged edits and leave edit mode. */
    ASSERT(hex_edit_save());
    hex_edit_cancel();
    ASSERT_EQ(global_cfg.editing, 0);
    ASSERT_EQ(file_byte(8), (uint8_t)(initial[8] ^ 0xffu));

    /* LHIEW_PLUGIN_RELOAD reloads file size and disk contents cleanly. */
    ASSERT_EQ(setenv("LHIEW_SAMPLE_PLUGIN_ACTION", "reload", 1), 0);
    ASSERT(plugin_run_file(LHIEW_TEST_SAMPLE_PLUGIN, 0, &res));
    ASSERT_EQ(res.code, LHIEW_PLUGIN_RELOAD);
    ASSERT_EQ(res.reloaded, 1);
    ASSERT_EQ(global_cfg.num_bytes, (size_t)20);
    char trailer[5] = {0};
    ASSERT(file_read(16, trailer, 4));
    ASSERT_STR_EQ(trailer, "RLD!");

    /* LHIEW_PLUGIN_ERROR reports error status cleanly. */
    ASSERT_EQ(setenv("LHIEW_SAMPLE_PLUGIN_ACTION", "error", 1), 0);
    ASSERT(!plugin_run_file(LHIEW_TEST_SAMPLE_PLUGIN, 0, &res));
    ASSERT_EQ(res.code, LHIEW_PLUGIN_ERROR);
    ASSERT_STR_EQ(res.error, "Simulated plugin failure");
    unsetenv("LHIEW_SAMPLE_PLUGIN_ACTION");

    fclose(global_cfg.fp);
    global_cfg.fp = NULL;
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    remove_if_exists(file_path);
    remove_if_exists(backup_path);
}

static void test_f11_menu_interaction_and_rendering(void) {
    reset_editor();

    char dir[] = "/tmp/lhiew-f11dir-XXXXXX";
    setup_plugin_dir(dir);
    char ini_path[512];
    snprintf(ini_path, sizeof(ini_path), "%s/hemkeys.ini", dir);
    const char *ini = "[HemKeys 7.45]\nc: sample\ne: elf_insp\n";
    ASSERT(write_file_bytes(ini_path, ini, strlen(ini)));

    char file_path[] = "/tmp/lhiew-f11file-XXXXXX";
    int fd = mkstemp(file_path);
    ASSERT(fd >= 0);
    close(fd);
    ASSERT(write_file_bytes(file_path, "HELLO_PLUGIN", 12));
    ASSERT(open_file(file_path));

    ASSERT_EQ(plugin_scan_dir(dir), (size_t)2);
    plugin_menu_open();
    ASSERT_EQ(global_cfg.plugin_menu, 1);
    /* Defaults to first compatible plugin (index 1: Sample Plugin). */
    ASSERT_EQ(global_cfg.plugin_choice, (size_t)1);

    /* Render F11 menu at 80x24 and verify visible content. */
    append_buffer ab = ABUF_INIT;
    editor_draw_screen(&ab);
    char *plain = plain_output(&ab);
    ASSERT(strstr(plain, "Plugins 2/2 (1 active) | Raw") != NULL);
    ASSERT(strstr(plain, "[e] - ELF Inspector (N/A)") != NULL);
    ASSERT(strstr(plain, ">[c] * Sample Plugin") != NULL);
    free(plain);
    free_append_buffer(&ab);

    /* Render cleanly at minimum size 24x5 as well. */
    editor_resize(5, 24);
    ab = (append_buffer)ABUF_INIT;
    editor_draw_screen(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "Plugins 2/2") != NULL);
    free(plain);
    free_append_buffer(&ab);
    editor_resize(24, 80);

    /* Navigate up to incompatible ELF Inspector and press Enter: refused without closing. */
    plugin_menu_keypress(ARROW_UP);
    ASSERT_EQ(global_cfg.plugin_choice, (size_t)0);
    plugin_menu_keypress('\r');
    ASSERT_EQ(global_cfg.plugin_menu, 1);
    ASSERT(strstr(global_cfg.statusmsg, "does not support Raw") != NULL);

    /* Press single-key hemkeys.ini shortcut 'c': executes Sample Plugin and closes menu. */
    ASSERT_EQ(setenv("LHIEW_SAMPLE_PLUGIN_ACTION", "checksum", 1), 0);
    plugin_menu_keypress('c');
    unsetenv("LHIEW_SAMPLE_PLUGIN_ACTION");
    ASSERT_EQ(global_cfg.plugin_menu, 0);
    ASSERT(strstr(global_cfg.statusmsg, "FNV1a=0x") != NULL);

    /* Esc and F11 both close the menu. */
    plugin_menu_open();
    ASSERT_EQ(global_cfg.plugin_menu, 1);
    plugin_menu_keypress('\x1b');
    ASSERT_EQ(global_cfg.plugin_menu, 0);

    plugin_menu_open();
    ASSERT_EQ(global_cfg.plugin_menu, 1);
    plugin_menu_keypress(F11_KEY);
    ASSERT_EQ(global_cfg.plugin_menu, 0);

    /* Empty plugin menu renders helpful notice and closes on Esc. */
    plugin_unload_all();
    ASSERT_EQ(plugin_scan_dir("/tmp/lhiew-empty-plugins-none"), (size_t)0);
    plugin_menu_open();
    ab = (append_buffer)ABUF_INIT;
    editor_draw_screen(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "Plugins 0") != NULL);
    ASSERT(strstr(plain, "No plugins loaded") != NULL);
    ASSERT(strstr(plain, "use ~/.config/lhiew/plugins or LHIEW_PLUGIN_DIR") != NULL);
    free(plain);
    free_append_buffer(&ab);
    plugin_menu_keypress('\x1b');
    ASSERT_EQ(global_cfg.plugin_menu, 0);

    plugin_unload_all();
    fclose(global_cfg.fp);
    global_cfg.fp = NULL;
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    remove_if_exists(file_path);
    cleanup_plugin_dir(dir);
}

int main(void) {
    printf("test_plugin:\n");
    RUN_TEST(test_discovery_abi_and_symbol_rejection);
    RUN_TEST(test_file_mask_filtering_raw_and_elf);
    RUN_TEST(test_hemkeys_ini_parsing_and_prefix_matching);
    RUN_TEST(test_execution_patch_goto_block_and_reload);
    RUN_TEST(test_f11_menu_interaction_and_rendering);
    TEST_REPORT();
}
