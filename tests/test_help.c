#include "lhiew/types.h"
#include "test_harness.h"
#include "lhiew/addressing.h"
#include "lhiew/append_buffer.h"
#include "lhiew/architecture.h"
#include "lhiew/binary.h"
#include "lhiew/block.h"
#include "lhiew/clipboard.h"
#include "lhiew/config.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/help.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/macros.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char tmp_bin[128];
static char tmp_hlp[128];
static char tmp_ini[128];

static void cleanup_all(void) {
    if (global_cfg.editing)
        hex_edit_cancel();
    if (global_cfg.fp) {
        fclose(global_cfg.fp);
        global_cfg.fp = NULL;
    }
    free(global_cfg.filename);
    global_cfg.filename = NULL;
    free(global_cfg.disassembler_buffer);
    global_cfg.disassembler_buffer = NULL;
    if (tmp_bin[0]) {
        char backup[160];
        snprintf(backup, sizeof(backup), "%s.backup", tmp_bin);
        unlink(backup);
        unlink(tmp_bin);
        tmp_bin[0] = '\0';
    }
    if (tmp_hlp[0]) {
        unlink(tmp_hlp);
        tmp_hlp[0] = '\0';
    }
    if (tmp_ini[0]) {
        unlink(tmp_ini);
        tmp_ini[0] = '\0';
    }
    help_reset_builtin();
    RESET_GLOBAL_CFG();
}

static int make_temp_file(char *path_buf, size_t buf_size, const char *tmpl,
                          const void *data, size_t len) {
    if (path_buf[0])
        unlink(path_buf);
    snprintf(path_buf, buf_size, "%s", tmpl);
    int fd = mkstemp(path_buf);
    if (fd < 0)
        return 0;
    const uint8_t *bytes = data;
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, bytes + written, len - written);
        if (n <= 0) {
            close(fd);
            unlink(path_buf);
            path_buf[0] = '\0';
            return 0;
        }
        written += (size_t)n;
    }
    close(fd);
    return 1;
}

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

static int frame_fits(const append_buffer *ab, size_t rows, size_t cols) {
    size_t row = 0, col = 0;
    for (size_t i = 0; i < ab->len; ++i) {
        unsigned char byte = (unsigned char)ab->buffer[i];
        if (byte == '\x1b') {
            if (++i >= ab->len || ab->buffer[i] != '[')
                return 0;
            size_t start = ++i;
            while (i < ab->len && !(ab->buffer[i] >= '@' && ab->buffer[i] <= '~'))
                ++i;
            if (i == ab->len)
                return 0;
            if (ab->buffer[i] == 'K' && col == cols)
                return 0;
            if (ab->buffer[i] == 'H') {
                char parameters[64] = {0};
                size_t length = i - start;
                if (length >= sizeof(parameters))
                    return 0;
                memcpy(parameters, ab->buffer + start, length);
                size_t terminal_row = 1, terminal_col = 1;
                if (length && sscanf(parameters, "%zu;%zu", &terminal_row, &terminal_col) != 2)
                    return 0;
                if (!terminal_row || !terminal_col || terminal_row > rows || terminal_col > cols)
                    return 0;
                row = terminal_row - 1;
                col = terminal_col - 1;
            }
        } else if (byte == '\r') {
            col = 0;
        } else if (byte == '\n') {
            if (++row >= rows)
                return 0;
        } else {
            if (byte < 32 || byte >= 127 || row >= rows || col >= cols)
                return 0;
            ++col;
        }
    }
    return 1;
}

/* Dispatch a key with stdin/stdout on /dev/null so TIOCGWINSZ never overrides
   the explicit test geometry on interactive terminals. */
static void dispatch_key_headless(int key) {
    fflush(stdout);
    int devnull = open("/dev/null", O_RDWR);
    if (devnull < 0) {
        editor_dispatch_key(key);
        return;
    }
    int saved_in = dup(STDIN_FILENO);
    int saved_out = dup(STDOUT_FILENO);
    if (saved_in >= 0 && saved_out >= 0) {
        (void)dup2(devnull, STDIN_FILENO);
        (void)dup2(devnull, STDOUT_FILENO);
        editor_dispatch_key(key);
        (void)dup2(saved_in, STDIN_FILENO);
        (void)dup2(saved_out, STDOUT_FILENO);
    } else {
        editor_dispatch_key(key);
    }
    if (saved_in >= 0)
        close(saved_in);
    if (saved_out >= 0)
        close(saved_out);
    close(devnull);
}

static int read_seq_from_pipe(const char *seq, size_t len) {
    int fds[2];
    if (pipe(fds) != 0)
        return -1;
    int saved_stdin = dup(STDIN_FILENO);
    if (saved_stdin < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    ssize_t w = write(fds[1], seq, len);
    close(fds[1]);
    if (w != (ssize_t)len || dup2(fds[0], STDIN_FILENO) < 0) {
        close(fds[0]);
        close(saved_stdin);
        return -1;
    }
    close(fds[0]);
    int key = editor_read_key();
    dup2(saved_stdin, STDIN_FILENO);
    close(saved_stdin);
    return key;
}

static void put16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32_le(uint8_t *p, uint32_t v) {
    for (size_t i = 0; i < 4; ++i)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void put64_le(uint8_t *p, uint64_t v) {
    for (size_t i = 0; i < 8; ++i)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* Minimal ELF64 x86-64 with PT_LOAD at file offset 0x100 -> VA 0x401000, size 0x40. */
static void make_elf64(uint8_t data[512]) {
    memset(data, 0, 512);
    memcpy(data, "\x7f" "ELF", 4);
    data[4] = 2;
    data[5] = 1;
    data[6] = 1;
    put16_le(data + 16, 2);
    put16_le(data + 18, 62);
    put32_le(data + 20, 1);
    put64_le(data + 24, 0x401004);
    put64_le(data + 32, 64);
    put16_le(data + 52, 64);
    put16_le(data + 54, 56);
    put16_le(data + 56, 1);
    put32_le(data + 64, 1);
    put32_le(data + 68, 5);
    put64_le(data + 72, 0x100);
    put64_le(data + 80, 0x401000);
    put64_le(data + 96, 0x40);
    put64_le(data + 104, 0x40);
    memset(data + 0x100, 0x90, 0x40);
}

static void make_pe32(uint8_t data[1024]) {
    memset(data, 0, 1024);
    data[0] = 'M';
    data[1] = 'Z';
    put32_le(data + 60, 0x80);
    data[0x80] = 'P';
    data[0x81] = 'E';
    put16_le(data + 0x84, 0x14c);
    put16_le(data + 0x86, 1);
    put16_le(data + 0x94, 96);
    put16_le(data + 0x98, 0x10b);
    put32_le(data + 0x98 + 16, 0x1000);
    put32_le(data + 0x98 + 28, 0x400000);
    put32_le(data + 0x98 + 32, 0x1000);
    put32_le(data + 0x98 + 36, 0x200);
    size_t sec0 = 0x98 + 96;
    memcpy(data + sec0, ".text", 5);
    put32_le(data + sec0 + 8, 0x100);
    put32_le(data + sec0 + 12, 0x1000);
    put32_le(data + sec0 + 16, 0x100);
    put32_le(data + sec0 + 20, 0x200);
    put32_le(data + sec0 + 36, 0x60000020);
}

static void make_te(uint8_t data[256]) {
    memset(data, 0, 256);
    data[0] = 'V';
    data[1] = 'Z';
    put16_le(data + 2, 0x8664); /* x86-64 */
    data[4] = 1;                /* 1 section */
    put16_le(data + 6, 40);     /* stripped size = 0 */
    put32_le(data + 8, 0x1000); /* entry RVA */
    put64_le(data + 16, 0x100000);
    memcpy(data + 40, ".text", 5);
    put32_le(data + 40 + 8, 0x40);
    put32_le(data + 40 + 12, 0x1000);
    put32_le(data + 40 + 16, 0x40);
    put32_le(data + 40 + 20, 0x80);
    put32_le(data + 40 + 36, 0x60000020);
}

static void make_macho64(uint8_t data[512]) {
    memset(data, 0, 512);
    put32_le(data + 0, 0xfeedfacf);
    put32_le(data + 4, 0x01000007);
    put32_le(data + 16, 1);
    put32_le(data + 20, 72);
    size_t cmd = 32;
    put32_le(data + cmd + 0, 0x19);
    put32_le(data + cmd + 4, 72);
    memcpy(data + cmd + 8, "__TEXT", 6);
    put64_le(data + cmd + 24, UINT64_C(0x100000100));
    put64_le(data + cmd + 32, 0x40);
    put64_le(data + cmd + 40, 0x100);
    put64_le(data + cmd + 48, 0x40);
    put32_le(data + cmd + 60, 5);
}

static void make_mz_or_stub(uint8_t data[1024], const char *sig2) {
    memset(data, 0, 1024);
    data[0] = 'M';
    data[1] = 'Z';
    put16_le(data + 2, 0);
    put16_le(data + 4, 2); /* 2 pages = 1024 bytes */
    put16_le(data + 8, 4); /* header = 64 bytes */
    if (!sig2)
        return;
    put32_le(data + 60, 0x80);
    uint8_t *h = data + 0x80;
    h[0] = (uint8_t)sig2[0];
    h[1] = (uint8_t)sig2[1];
    if (!strcmp(sig2, "NE")) {
        put16_le(h + 20, 0x00); /* initial IP */
        put16_le(h + 22, 1);    /* initial CS (1-based seg 1) */
        put16_le(h + 28, 1);    /* 1 segment */
        put16_le(h + 34, 0x40); /* segment table at 0xc0 */
        put16_le(h + 50, 4);    /* align shift 4 (16-byte sectors) */
        h[54] = 2;              /* Windows */
        put16_le(data + 0xc0, 0x20); /* offset 0x200 */
        put16_le(data + 0xc2, 0x40); /* length 0x40 */
        put16_le(data + 0xc4, 0x0000);
        put16_le(data + 0xc6, 0x40);
    } else if (!strcmp(sig2, "LE") || !strcmp(sig2, "LX")) {
        int is_lx = sig2[1] == 'X';
        put16_le(h + 8, 2);     /* 386 */
        put16_le(h + 10, 1);    /* OS/2 */
        put32_le(h + 0x14, 1);  /* 1 page */
        put32_le(h + 0x18, 1);  /* start_obj = 1 */
        put32_le(h + 0x1c, 0);  /* EIP = 0 */
        put32_le(h + 0x28, 0x100); /* page_size = 256 */
        put32_le(h + 0x2c, is_lx ? 0 : 0x100);
        put32_le(h + 0x40, 0xb0); /* objtab */
        put32_le(h + 0x44, 1);    /* 1 object */
        put32_le(h + 0x48, 0xc8); /* objmap */
        put32_le(h + 0x80, 0x200); /* datapage = 0x200 */
        put32_le(h + 0xb0, 0x100); /* virtual_size */
        put32_le(h + 0xb4, 0x10000); /* reloc_base_addr */
        put32_le(h + 0xb8, 0x2005); /* readable | exec | big */
        put32_le(h + 0xbc, 1);
        put32_le(h + 0xc0, 1);
        if (is_lx) {
            put32_le(h + 0xc8, 0);
            put16_le(h + 0xcc, 0x100);
            put16_le(h + 0xce, 0);
        } else {
            h[0xc8] = 0;
            h[0xc9] = 0;
            h[0xca] = 1;
            h[0xcb] = 0;
        }
    }
}

static int open_temp_bytes(const void *data, size_t len) {
    if (global_cfg.editing)
        hex_edit_cancel();
    if (tmp_bin[0]) {
        char backup[160];
        snprintf(backup, sizeof(backup), "%s.backup", tmp_bin);
        unlink(backup);
        unlink(tmp_bin);
        tmp_bin[0] = '\0';
    }
    if (!make_temp_file(tmp_bin, sizeof(tmp_bin), "/tmp/lhiew-help-bin-XXXXXX", data, len))
        return 0;
    return open_file(tmp_bin);
}

static void make_nlm(uint8_t data[512]) {
    memset(data, 0, 512);
    memcpy(data, "NetWare Loadable Module\x1a", 24);
    put32_le(data + 24, 4); /* version 4 */
    data[28] = 4;
    memcpy(data + 29, "TEST", 4);
    /* Place minimal code segment after NLM header (offset 0x100, size 0x40). */
    put32_le(data + 42, 0x100);
    put32_le(data + 46, 0x40);
    put32_le(data + 110, 0); /* entry offset inside code */
}

/* --- 1. F1 / Shift-Tab / SGR Mouse key decoding --- */

static void test_f1_shift_tab_and_mouse_decoding(void) {
    cleanup_all();
    init_editor(24, 80);

    ASSERT_EQ(read_seq_from_pipe("\x1bOP", 3), F1_KEY);
    ASSERT_EQ(read_seq_from_pipe("\x1b[11~", 5), F1_KEY);
    ASSERT_EQ(read_seq_from_pipe("\x1b[1;1P", 6), F1_KEY);

    /* Preserve Shift-F1 and Alt-F1 decoding. */
    ASSERT_EQ(read_seq_from_pipe("\x1b[1;2P", 6), SHIFT_F1);
    ASSERT_EQ(read_seq_from_pipe("\x1bO2P", 4), SHIFT_F1);
    ASSERT_EQ(read_seq_from_pipe("\x1b[11;2~", 7), SHIFT_F1);
    ASSERT_EQ(read_seq_from_pipe("\x1b[1;3P", 6), ALT_F1);
    ASSERT_EQ(read_seq_from_pipe("\x1bO3P", 4), ALT_F1);

    /* Shift-Tab (CSI Z). */
    ASSERT_EQ(read_seq_from_pipe("\x1b[Z", 3), SHIFT_TAB);

    /* SGR mouse press, release, wheel up, wheel down. */
    ASSERT_EQ(read_seq_from_pipe("\x1b[<0;15;4M", 10), MOUSE_EVENT);
    ASSERT_EQ(global_cfg.last_mouse_button, 0);
    ASSERT_EQ(global_cfg.last_mouse_col, 15u);
    ASSERT_EQ(global_cfg.last_mouse_row, 4u);
    ASSERT_EQ(global_cfg.last_mouse_release, 0);

    ASSERT_EQ(read_seq_from_pipe("\x1b[<0;15;4m", 10), MOUSE_EVENT);
    ASSERT_EQ(global_cfg.last_mouse_button, 0);
    ASSERT_EQ(global_cfg.last_mouse_col, 15u);
    ASSERT_EQ(global_cfg.last_mouse_row, 4u);
    ASSERT_EQ(global_cfg.last_mouse_release, 1);

    ASSERT_EQ(read_seq_from_pipe("\x1b[<64;10;8M", 11), MOUSE_EVENT);
    ASSERT_EQ(global_cfg.last_mouse_button, 64);
    ASSERT_EQ(global_cfg.last_mouse_col, 10u);
    ASSERT_EQ(global_cfg.last_mouse_row, 8u);
    ASSERT_EQ(global_cfg.last_mouse_release, 0);

    ASSERT_EQ(read_seq_from_pipe("\x1b[<65;120;40M", 13), MOUSE_EVENT);
    ASSERT_EQ(global_cfg.last_mouse_button, 65);
    ASSERT_EQ(global_cfg.last_mouse_col, 120u);
    ASSERT_EQ(global_cfg.last_mouse_row, 40u);

    /* Malformed SGR sequences are consumed cleanly without returning MOUSE_EVENT. */
    ASSERT_EQ(read_seq_from_pipe("\x1b[<0;10M", 8), 0);
    ASSERT_EQ(read_seq_from_pipe("\x1b[<;10;5M", 9), 0);
    ASSERT_EQ(read_seq_from_pipe("\x1b[<0;99999;1M", 13), 0);
    ASSERT_EQ(read_seq_from_pipe("\x1b[<0;10;5X", 10), 0);

    cleanup_all();
}

/* --- 2. Context-sensitive F1 Help Viewer --- */

static void test_help_context_selection_and_navigation(void) {
    cleanup_all();
    init_editor(12, 80);

    /* Built-in help must expose all 8 structured sections. */
    static const char *const expected_sections[] = {
        "General",
        "Navigation",
        "Hex Editing",
        "Blocks",
        "Search & Strings",
        "Disassembler",
        "Executables",
        "Tools & Macros",
    };
    ASSERT_EQ(help_section_count(), sizeof(expected_sections) / sizeof(expected_sections[0]));
    for (size_t i = 0; i < sizeof(expected_sections) / sizeof(expected_sections[0]); ++i) {
        size_t idx = 99;
        ASSERT(help_find_section(expected_sections[i], &idx));
        ASSERT_EQ(idx, i);
        const helpSection *sec = help_section(idx);
        ASSERT(sec != NULL);
        ASSERT_GT(sec->line_count, 0u);
        ASSERT_GT(sec->link_count, 0u);
    }

    /* Context-sensitive section selection across editor modes and overlays. */
    global_cfg.mode = TEXT_MODE;
    ASSERT_STR_EQ(help_context_section_name(), "General");

    global_cfg.mode = DISASSEMBLER_MODE;
    ASSERT_STR_EQ(help_context_section_name(), "Disassembler");

    global_cfg.editing = 1;
    ASSERT_STR_EQ(help_context_section_name(), "Hex Editing");

    global_cfg.executable_browser = 1;
    ASSERT_STR_EQ(help_context_section_name(), "Executables");
    global_cfg.executable_browser = 0;

    global_cfg.search_prompt = 1;
    ASSERT_STR_EQ(help_context_section_name(), "Search & Strings");
    global_cfg.search_prompt = 0;

    global_cfg.goto_prompt = 1;
    ASSERT_STR_EQ(help_context_section_name(), "Navigation");
    global_cfg.goto_prompt = 0;

    global_cfg.macro_manager = 1;
    ASSERT_STR_EQ(help_context_section_name(), "Tools & Macros");
    global_cfg.macro_manager = 0;

    global_cfg.editing = 0;
    global_cfg.mode = HEX_MODE;
    global_cfg.num_bytes = 64;
    ASSERT(block_select_all());
    ASSERT_STR_EQ(help_context_section_name(), "Blocks");
    block_clear();

    /* Pressing F1 in Disassembler mode opens directly on [Disassembler]. */
    global_cfg.mode = DISASSEMBLER_MODE;
    dispatch_key_headless(F1_KEY);
    ASSERT_EQ(global_cfg.help_viewer, 1);
    ASSERT_STR_EQ(help_section(global_cfg.help_section)->name, "Disassembler");

    /* Tab cycles forward through topics; Shift-Tab cycles backward. */
    dispatch_key_headless('\t');
    ASSERT_STR_EQ(help_section(global_cfg.help_section)->name, "Executables");
    dispatch_key_headless(SHIFT_TAB);
    ASSERT_STR_EQ(help_section(global_cfg.help_section)->name, "Disassembler");

    /* Scroll down to the bottom "See also: +[General]  +[Navigation]  +[Executables]" line. */
    dispatch_key_headless(END_KEY);
    const helpSection *disasm_sec = help_section(global_cfg.help_section);
    ASSERT_EQ(global_cfg.help_line, disasm_sec->line_count - 1);
    /* Move right to select second link (+[Navigation]) on the line and press Enter. */
    dispatch_key_headless(ARROW_RIGHT);
    dispatch_key_headless('\r');
    ASSERT_STR_EQ(help_section(global_cfg.help_section)->name, "Navigation");
    ASSERT_EQ(global_cfg.help_line, 0u);

    /* Backspace pops topic history back to [Disassembler]. */
    dispatch_key_headless(127);
    ASSERT_STR_EQ(help_section(global_cfg.help_section)->name, "Disassembler");

    /* Home / PgDn / PgUp / j / k scrolling. */
    dispatch_key_headless(HOME_KEY);
    ASSERT_EQ(global_cfg.help_line, 0u);
    dispatch_key_headless('j');
    ASSERT_EQ(global_cfg.help_line, 1u);
    dispatch_key_headless('k');
    ASSERT_EQ(global_cfg.help_line, 0u);
    dispatch_key_headless(PAGE_DOWN);
    ASSERT_GT(global_cfg.help_line, 0u);
    dispatch_key_headless(PAGE_UP);
    ASSERT_EQ(global_cfg.help_line, 0u);

    /* Render Help Viewer cleanly across all supported terminal sizes. */
    const size_t sizes[][2] = {{5, 24}, {10, 40}, {24, 80}, {40, 120}};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        editor_resize(sizes[i][0], sizes[i][1]);
        append_buffer ab = ABUF_INIT;
        editor_draw_screen(&ab);
        ASSERT(frame_fits(&ab, sizes[i][0], sizes[i][1]));
        char *plain = plain_output(&ab);
        ASSERT(strstr(plain, "Help [Disassembler]") != NULL);
        free(plain);
        free_append_buffer(&ab);
    }

    /* Esc and F1 both close help without disturbing underlying state. */
    global_cfg.executable_browser = 1;
    dispatch_key_headless('\x1b');
    ASSERT_EQ(global_cfg.help_viewer, 0);
    ASSERT_EQ(global_cfg.executable_browser, 1);

    dispatch_key_headless(F1_KEY);
    ASSERT_EQ(global_cfg.help_viewer, 1);
    ASSERT_STR_EQ(help_section(global_cfg.help_section)->name, "Executables");
    dispatch_key_headless(F1_KEY);
    ASSERT_EQ(global_cfg.help_viewer, 0);
    ASSERT_EQ(global_cfg.executable_browser, 1);
    global_cfg.executable_browser = 0;

    cleanup_all();
}

/* --- 3. [HiewHelp 7.00] external file loader & +[Section] links --- */

static void test_help_external_file_parser(void) {
    cleanup_all();
    init_editor(24, 80);

    const char *custom_hlp =
        "; Leading file comment\n"
        "[HiewHelp 7.00]\n"
        "; Comment after header\n"
        "[Intro]\n"
        "Welcome to custom help\n"
        "; This comment line must be skipped\n"
        "  ; Indented semicolon line is preserved\n"
        "Jump to +[Second] or +[Missing]\n"
        "[Second]\n"
        "Second topic body\n"
        "Back to +[Intro]\n"
        "[End]\n"
        "[IgnoredAfterEnd]\n"
        "Should never be parsed\n";

    ASSERT(make_temp_file(tmp_hlp, sizeof(tmp_hlp), "/tmp/lhiew-help-XXXXXX",
                          custom_hlp, strlen(custom_hlp)));
    ASSERT(help_load_file(tmp_hlp));
    ASSERT_EQ(help_section_count(), 2u);

    const helpSection *s0 = help_section(0);
    const helpSection *s1 = help_section(1);
    ASSERT(s0 != NULL && s1 != NULL);
    ASSERT_STR_EQ(s0->name, "Intro");
    ASSERT_STR_EQ(s1->name, "Second");
    ASSERT_EQ(s0->line_count, 3u);
    ASSERT_STR_EQ(s0->lines[0], "Welcome to custom help");
    ASSERT_STR_EQ(s0->lines[1], "  ; Indented semicolon line is preserved");
    ASSERT_STR_EQ(s0->lines[2], "Jump to +[Second] or +[Missing]");
    ASSERT_EQ(s0->link_count, 2u);
    ASSERT_STR_EQ(s0->links[0].target, "Second");
    ASSERT_STR_EQ(s0->links[1].target, "Missing");

    /* Section after [End] was ignored. */
    size_t idx = 0;
    ASSERT(!help_find_section("IgnoredAfterEnd", &idx));

    /* Follow +[Second] link interactively, then click +[Intro] via mouse! */
    help_open_section("Intro");
    global_cfg.help_line = 2;
    global_cfg.help_link_index = 0;
    dispatch_key_headless('\r');
    ASSERT_EQ(global_cfg.help_section, 1u);

    /* Mouse click directly on +[Intro] at line 1 (1-based row 3), col 10 (0-based 9). */
    global_cfg.last_mouse_button = 0;
    global_cfg.last_mouse_release = 0;
    global_cfg.last_mouse_row = 3;
    global_cfg.last_mouse_col = 10;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.help_section, 0u);

    /* Following broken link reports status without crashing or leaving topic. */
    global_cfg.help_line = 2;
    global_cfg.help_link_index = 1;
    dispatch_key_headless('\r');
    ASSERT_EQ(global_cfg.help_section, 0u);
    ASSERT(strstr(global_cfg.statusmsg, "not found") != NULL);

    /* Malformed help files are rejected without replacing active topics. */
    static const char *const bad_files[] = {
        "",
        "Missing header\n[A]\nhello\n",
        "[HiewMacro 1.0]\n[A]\nhello\n",
        "[HiewHelp 7.00]\n[End]\n",
    };
    for (size_t i = 0; i < sizeof(bad_files) / sizeof(bad_files[0]); ++i) {
        ASSERT(!help_load_buffer(bad_files[i], strlen(bad_files[i])));
        ASSERT_EQ(help_section_count(), 2u);
        ASSERT_STR_EQ(help_section(0)->name, "Intro");
    }
    const char hiew_file[] =
        "                [HiewHelp 7.00]\r\n\r\n * To activate:   press F1\r\n;\r\n"
        "[StringEdit]\r\n Enter             - enter string\r\n[FindEdit]\r\n+[StringEdit]\r\n"
        "[End]              *** End of helpfile ***\r\n[Not read]\r\n";
    ASSERT(help_load_buffer(hiew_file, sizeof(hiew_file) - 1));
    ASSERT_EQ(help_section_count(), 2u);
    ASSERT_STR_EQ(help_section(0)->name, "StringEdit");
    ASSERT_EQ(help_section(0)->line_count, 1u);
    ASSERT_EQ(help_section(1)->link_count, 1u);

    /* Embedded NUL is rejected. */
    const char nul_hlp[] = "[HiewHelp 7.00]\n[A]\nhi\0there\n[End]\n";
    ASSERT(!help_load_buffer(nul_hlp, sizeof(nul_hlp) - 1));
    ASSERT(!help_load_file("/tmp/lhiew-does-not-exist-999999.hlp"));

    help_reset_builtin();
    ASSERT_EQ(help_section_count(), 8u);
    cleanup_all();
}

/* --- 4. SGR Mouse click coordinate mapping & wheel scrolling --- */

static void test_mouse_ini_click_mapping_and_wheel(void) {
    cleanup_all();
    init_editor(24, 80);

    /* Default mouse_enabled is 0; INI Mouse = On/Off toggles it. */
    ASSERT_EQ(global_cfg.mouse_enabled, 0);
    const char *ini_on = "[HiewIni 8.86]\nMouse = On\n";
    ASSERT(make_temp_file(tmp_ini, sizeof(tmp_ini), "/tmp/lhiew-mouse-ini-XXXXXX",
                          ini_on, strlen(ini_on)));
    ASSERT(config_load_ini(tmp_ini));
    ASSERT_EQ(global_cfg.mouse_enabled, 1);

    const char *ini_off = "Mouse = Off\n";
    ASSERT(make_temp_file(tmp_ini, sizeof(tmp_ini), "/tmp/lhiew-mouse-ini2-XXXXXX",
                          ini_off, strlen(ini_off)));
    ASSERT(config_load_ini(tmp_ini));
    ASSERT_EQ(global_cfg.mouse_enabled, 0);

    /* Set up a 128-byte buffer (x86-64 instructions: mov eax, 0x12345678 (5B); nop (1B) ...). */
    uint8_t code[128];
    for (size_t i = 0; i < sizeof(code); ++i)
        code[i] = 0x90;
    code[0] = 0xb8; code[1] = 0x78; code[2] = 0x56; code[3] = 0x34; code[4] = 0x12; /* 5 bytes */
    code[5] = 0x90; /* 1 byte */
    code[6] = 0x83; code[7] = 0xc0; code[8] = 0x01; /* add eax, 1 (3 bytes) */

    ASSERT(make_temp_file(tmp_bin, sizeof(tmp_bin), "/tmp/lhiew-mouse-bin-XXXXXX",
                          code, sizeof(code)));
    ASSERT(open_file(tmp_bin));

    /* --- Text mode left click and wheel --- */
    global_cfg.mode = TEXT_MODE;
    editor_resize(10, 40); /* 8 content rows, 40 cols */
    global_cfg.cur_byte = 0;
    global_cfg.rowoff = 0;
    switch_mode();

    /* Click row 2 (y=1), col 6 (x=5) -> byte 1*40 + 5 = 45. */
    global_cfg.last_mouse_button = 0;
    global_cfg.last_mouse_release = 0;
    global_cfg.last_mouse_row = 2;
    global_cfg.last_mouse_col = 6;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 45u);

    /* Mouse release event at another location must NOT move cursor. */
    global_cfg.last_mouse_release = 1;
    global_cfg.last_mouse_row = 1;
    global_cfg.last_mouse_col = 1;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 45u);

    /* Wheel down (65) moves down one row (45 + 40 = 85); wheel up (64) moves back (45). */
    global_cfg.last_mouse_release = 0;
    global_cfg.last_mouse_button = 65;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 85u);
    global_cfg.last_mouse_button = 64;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 45u);

    /* --- Hex mode left click in HEX pane, ASCII pane, and gutter --- */
    global_cfg.mode = HEX_MODE;
    editor_resize(10, 80); /* 8 content rows, 16 bytes/row; offset=8, hex_start=10, ascii_start=60 */
    global_cfg.cur_byte = 0;
    global_cfg.rowoff = 0;
    switch_mode();
    ASSERT_EQ(global_cfg.cur_screencols, 16u);

    /* Click row 2 (y=1 -> row offset 16), HEX byte 3: x = 10 + 3*3 = 19 -> 1-based col 20. */
    global_cfg.last_mouse_button = 0;
    global_cfg.last_mouse_release = 0;
    global_cfg.last_mouse_row = 2;
    global_cfg.last_mouse_col = 20;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 19u);

    /* Click row 3 (y=2 -> row offset 32), ASCII byte 5: x = 60 + 5 = 65 -> 1-based col 66. */
    global_cfg.last_mouse_row = 3;
    global_cfg.last_mouse_col = 66;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 37u);

    /* Click row 4 (y=3 -> row offset 48), gutter col 3 -> moves to byte 48. */
    global_cfg.last_mouse_row = 4;
    global_cfg.last_mouse_col = 3;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 48u);

    /* In Hex edit mode, clicking ASCII switches edit_ascii=1, clicking low nibble sets edit_nibble=1. */
    ASSERT(hex_edit_begin());
    global_cfg.last_mouse_row = 1;
    global_cfg.last_mouse_col = 63; /* ASCII byte 2 (x=62 -> j=2) */
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 2u);
    ASSERT_EQ(global_cfg.edit_ascii, 1);
    ASSERT_EQ(global_cfg.edit_nibble, 0);

    global_cfg.last_mouse_row = 1;
    global_cfg.last_mouse_col = 18; /* HEX byte 2 low nibble: x = 10 + 2*3 + 1 = 17 -> col 18 */
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 2u);
    ASSERT_EQ(global_cfg.edit_ascii, 0);
    ASSERT_EQ(global_cfg.edit_nibble, 1);
    hex_edit_cancel();

    /* --- Disassembler mode left click (mnemonic & raw bytes) + wheel --- */
    global_cfg.mode = DISASSEMBLER_MODE;
    global_cfg.disassembler_mode = MODE_LONG_COMPAT_32;
    editor_resize(10, 80);
    global_cfg.cur_byte = 0;
    switch_mode();
    disassemble_block(0);
    /* Row 0: offset 0..5 (mov), Row 1: offset 5..6 (nop), Row 2: offset 6..9 (add). */
    ASSERT_EQ(global_cfg.disassembler_buffer[0].start_byte, 0u);
    ASSERT_EQ(global_cfg.disassembler_buffer[1].start_byte, 5u);
    ASSERT_EQ(global_cfg.disassembler_buffer[2].start_byte, 6u);

    /* Click row 3 (y=2, mnemonic col 50) -> offset 6. */
    global_cfg.last_mouse_button = 0;
    global_cfg.last_mouse_release = 0;
    global_cfg.last_mouse_row = 3;
    global_cfg.last_mouse_col = 50;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 6u);

    /* Click row 1 (y=0, raw bytes col for byte 2: x = 10 + 2*2 = 14 -> col 15) -> offset 2. */
    disassemble_block(0);
    global_cfg.last_mouse_row = 1;
    global_cfg.last_mouse_col = 15;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 2u);

    /* Wheel down/up in Disassembler mode moves between instructions. */
    global_cfg.cur_byte = 0;
    switch_mode();
    global_cfg.last_mouse_button = 65;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 5u);
    global_cfg.last_mouse_button = 64;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.cur_byte, 4u);

    /* --- Wheel & click in menus (architecture menu) --- */
    global_cfg.architecture_menu = 1;
    global_cfg.architecture_choice = 0;
    global_cfg.last_mouse_button = 65;
    global_cfg.last_mouse_release = 0;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.architecture_choice, 1u);
    global_cfg.last_mouse_button = 64;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.architecture_choice, 0u);
    /* Left click on 4th visible item (row 5 -> index 3). */
    global_cfg.last_mouse_button = 0;
    global_cfg.last_mouse_row = 5;
    global_cfg.last_mouse_col = 10;
    dispatch_key_headless(MOUSE_EVENT);
    ASSERT_EQ(global_cfg.architecture_choice, 3u);
    global_cfg.architecture_menu = 0;

    cleanup_all();
}

/* --- 5. Clipboard OSC 52, $ copy offset, and hex sanitization --- */

static size_t capture_stdout_during_key(int key, char *out, size_t out_size) {
    int fds[2];
    if (pipe(fds) != 0)
        return 0;
    fflush(stdout);
    int devnull = open("/dev/null", O_RDONLY);
    int saved_stdin = dup(STDIN_FILENO);
    int saved_stdout = dup(STDOUT_FILENO);
    if (devnull < 0 || saved_stdin < 0 || saved_stdout < 0) {
        if (devnull >= 0) close(devnull);
        if (saved_stdin >= 0) close(saved_stdin);
        if (saved_stdout >= 0) close(saved_stdout);
        close(fds[0]);
        close(fds[1]);
        return 0;
    }
    if (dup2(devnull, STDIN_FILENO) < 0 || dup2(fds[1], STDOUT_FILENO) < 0) {
        (void)dup2(saved_stdin, STDIN_FILENO);
        (void)dup2(saved_stdout, STDOUT_FILENO);
        close(devnull);
        close(saved_stdin);
        close(saved_stdout);
        close(fds[0]);
        close(fds[1]);
        return 0;
    }
    close(devnull);
    close(fds[1]);

    editor_dispatch_key(key);

    (void)dup2(saved_stdin, STDIN_FILENO);
    (void)dup2(saved_stdout, STDOUT_FILENO);
    close(saved_stdin);
    close(saved_stdout);

    size_t total = 0;
    while (total + 1 < out_size) {
        ssize_t n = read(fds[0], out + total, out_size - 1 - total);
        if (n <= 0)
            break;
        total += (size_t)n;
    }
    close(fds[0]);
    out[total] = '\0';
    return total;
}

static void test_clipboard_osc52_copy_and_sanitize(void) {
    cleanup_all();
    init_editor(24, 80);

    /* RFC 4648 base64 vectors wrapped in OSC 52. */
    char osc[128];
    ASSERT_EQ(clipboard_format_osc52("", 0, osc, sizeof(osc)), 8u);
    ASSERT_STR_EQ(osc, "\x1b]52;c;\x07");

    ASSERT_EQ(clipboard_format_osc52("f", 1, osc, sizeof(osc)), 12u);
    ASSERT_STR_EQ(osc, "\x1b]52;c;Zg==\x07");

    ASSERT_EQ(clipboard_format_osc52("fo", 2, osc, sizeof(osc)), 12u);
    ASSERT_STR_EQ(osc, "\x1b]52;c;Zm8=\x07");

    ASSERT_EQ(clipboard_format_osc52("foo", 3, osc, sizeof(osc)), 12u);
    ASSERT_STR_EQ(osc, "\x1b]52;c;Zm9v\x07");

    ASSERT_EQ(clipboard_format_osc52("foobar", 6, osc, sizeof(osc)), 16u);
    ASSERT_STR_EQ(osc, "\x1b]52;c;Zm9vYmFy\x07");

    ASSERT_EQ(clipboard_format_osc52("0x400078", 8, osc, sizeof(osc)), 20u);
    ASSERT_STR_EQ(osc, "\x1b]52;c;MHg0MDAwNzg=\x07");

    /* Buffer too small and oversized payload fail cleanly. */
    ASSERT_EQ(clipboard_format_osc52("foo", 3, osc, 12), 0u);
    ASSERT_EQ(clipboard_format_osc52("x", CLIPBOARD_MAX_BYTES + 1, osc, sizeof(osc)), 0u);
    ASSERT_EQ(clipboard_format_osc52(NULL, 1, osc, sizeof(osc)), 0u);

    /* $ key on raw file copies "0x1a" (no leading spaces) and confirms in status bar. */
    uint8_t raw[64];
    memset(raw, 0x90, sizeof(raw));
    ASSERT(open_temp_bytes(raw, sizeof(raw)));
    global_cfg.cur_byte = 0x1a;
    switch_mode();

    char formatted[40];
    ASSERT_EQ(clipboard_format_current_offset(formatted, sizeof(formatted)), 4u);
    ASSERT_STR_EQ(formatted, "0x1a");

    char captured[128];
    size_t cap_len = capture_stdout_during_key('$', captured, sizeof(captured));
    char expected_osc[128];
    size_t exp_len = clipboard_format_osc52("0x1a", 4, expected_osc, sizeof(expected_osc));
    ASSERT_EQ(cap_len, exp_len);
    ASSERT_STR_EQ(captured, expected_osc);
    ASSERT_STR_EQ(global_cfg.statusmsg, "Copied offset 0x1a to clipboard");

    /* With manual rebase, $ copies local .va and reports confirmation. */
    ASSERT(addressing_rebase("8000", 4));
    ASSERT_EQ(clipboard_format_current_offset(formatted, sizeof(formatted)), 5u);
    ASSERT_STR_EQ(formatted, ".801a");
    cap_len = capture_stdout_during_key('$', captured, sizeof(captured));
    exp_len = clipboard_format_osc52(".801a", 5, expected_osc, sizeof(expected_osc));
    ASSERT_EQ(cap_len, exp_len);
    ASSERT_STR_EQ(captured, expected_osc);
    ASSERT(strstr(global_cfg.statusmsg, "Copied offset 0x801a") != NULL);
    ASSERT(strstr(global_cfg.statusmsg, "to clipboard") != NULL);

    /* On mapped ELF64 region (0x104 -> VA 0x401004), $ copies ".401004". */
    uint8_t elf[512];
    make_elf64(elf);
    ASSERT(open_temp_bytes(elf, sizeof(elf)));
    global_cfg.cur_byte = 0x104;
    switch_mode();
    ASSERT_EQ(clipboard_format_current_offset(formatted, sizeof(formatted)), 7u);
    ASSERT_STR_EQ(formatted, ".401004");
    cap_len = capture_stdout_during_key('$', captured, sizeof(captured));
    exp_len = clipboard_format_osc52(".401004", 7, expected_osc, sizeof(expected_osc));
    ASSERT_EQ(cap_len, exp_len);
    ASSERT_STR_EQ(captured, expected_osc);
    ASSERT(strstr(global_cfg.statusmsg, "Copied offset 0x401004") != NULL);

    /* clipboard_sanitize_hex_number forgiving paste tests. */
    char clean[64];
    ASSERT_EQ(clipboard_sanitize_hex_number("  0x0040'1004 \r\n", 16, clean, sizeof(clean)), 8u);
    ASSERT_STR_EQ(clean, "00401004");

    ASSERT_EQ(clipboard_sanitize_hex_number("\t0XDEAD_BEEF ", 13, clean, sizeof(clean)), 8u);
    ASSERT_STR_EQ(clean, "DEADBEEF");

    ASSERT_EQ(clipboard_sanitize_hex_number("00007ff7`12345678", 17, clean, sizeof(clean)), 16u);
    ASSERT_STR_EQ(clean, "00007ff712345678");

    ASSERT_EQ(clipboard_sanitize_hex_number(" 12 34 h ", 9, clean, sizeof(clean)), 4u);
    ASSERT_STR_EQ(clean, "1234");

    ASSERT_EQ(clipboard_sanitize_hex_number("   ", 3, clean, sizeof(clean)), 0u);
    ASSERT_EQ(clipboard_sanitize_hex_number("0x", 2, clean, sizeof(clean)), 0u);
    ASSERT_EQ(clipboard_sanitize_hex_number("0x1234h", 7, clean, sizeof(clean)), 0u);
    ASSERT_EQ(clipboard_sanitize_hex_number("12g4", 4, clean, sizeof(clean)), 0u);
    ASSERT_EQ(clipboard_sanitize_hex_number("1234", 4, clean, 4), 0u); /* needs 5 for NUL */

    /* Pasted formatted offsets work seamlessly in F5 Goto. */
    ASSERT(editor_goto("  0x0000'0104  ", 15));
    ASSERT_EQ(global_cfg.cur_byte, 0x104u);
    ASSERT(editor_goto(". 0x0040_1010 ", 14));
    ASSERT_EQ(global_cfg.cur_byte, 0x110u);

    cleanup_all();
}

/* --- 6. Expanded status bar rendering at narrow and wide widths --- */

static void test_expanded_status_bar_narrow_and_wide(void) {
    cleanup_all();
    init_editor(24, 80);

    uint8_t elf[512];
    make_elf64(elf);
    ASSERT(make_temp_file(tmp_bin, sizeof(tmp_bin), "/tmp/lhiew-status-elf-XXXXXX",
                          elf, sizeof(elf)));
    ASSERT(open_file(tmp_bin));

    /* Wide (80 cols): percentage, compact flags [R >F], and [ELF] badge all appear. */
    global_cfg.cur_byte = 256; /* 50% of 512 */
    global_cfg.mode = TEXT_MODE;
    editor_resize(24, 80);

    append_buffer ab = ABUF_INIT;
    editor_draw_status_bar(&ab);
    char *plain = plain_output(&ab);
    ASSERT(strstr(plain, "256:512") != NULL);
    ASSERT(strstr(plain, "50%") != NULL);
    ASSERT(strstr(plain, "[R >F]") != NULL);
    ASSERT(strstr(plain, "[ELF]") != NULL);
    free(plain);
    free_append_buffer(&ab);

    /* Backward + block-scoped search -> [R <B], cur_byte=0 -> 0%, cur_byte=512 -> 100%. */
    global_cfg.search_backward = 1;
    global_cfg.search_block_only = 1;
    global_cfg.cur_byte = 0;
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "0%") != NULL);
    ASSERT(strstr(plain, "[R <B]") != NULL);
    free(plain);
    free_append_buffer(&ab);

    global_cfg.cur_byte = 512;
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "100%") != NULL);
    free(plain);
    free_append_buffer(&ab);

    /* Edit mode clean -> [W <B]; dirty -> [U <B]. */
    global_cfg.cur_byte = 0x100;
    ASSERT(hex_edit_begin());
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "[W <B]") != NULL);
    free(plain);
    free_append_buffer(&ab);

    ASSERT(hex_edit_set_byte(0x100, 0xcc));
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "[U <B]") != NULL);
    free(plain);
    free_append_buffer(&ab);
    hex_edit_cancel();

    /* Narrow (24 cols): optional pct/flags/badge omitted; core mode & offset fit cleanly. */
    editor_resize(5, 24);
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "256:512") != NULL);
    ASSERT(strstr(plain, "[ELF]") == NULL);
    ASSERT(strstr(plain, "[R ") == NULL);
    free(plain);
    free_append_buffer(&ab);

    editor_draw_screen(&ab);
    ASSERT(frame_fits(&ab, 5, 24));
    free_append_buffer(&ab);

    /* All container badges at 120 cols: PE, TE, Mach-O, NE, LE, LX, MZ, NLM, and Raw (no badge). */
    editor_resize(24, 120);
    global_cfg.search_backward = 0;
    global_cfg.search_block_only = 0;

    uint8_t pe[1024];
    make_pe32(pe);
    ASSERT(open_temp_bytes(pe, sizeof(pe)));
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "[PE]") != NULL);
    free(plain);
    free_append_buffer(&ab);

    uint8_t te[256];
    make_te(te);
    ASSERT(open_temp_bytes(te, sizeof(te)));
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "[TE]") != NULL);
    free(plain);
    free_append_buffer(&ab);

    uint8_t macho[512];
    make_macho64(macho);
    ASSERT(open_temp_bytes(macho, sizeof(macho)));
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "[Mach-O]") != NULL);
    free(plain);
    free_append_buffer(&ab);

    static const struct {
        const char *sig;
        const char *badge;
    } mz_variants[] = {
        {NULL, "[MZ]"},
        {"NE", "[NE]"},
        {"LE", "[LE]"},
        {"LX", "[LX]"},
    };
    for (size_t i = 0; i < sizeof(mz_variants) / sizeof(mz_variants[0]); ++i) {
        uint8_t mz[1024];
        make_mz_or_stub(mz, mz_variants[i].sig);
        ASSERT(open_temp_bytes(mz, sizeof(mz)));
        editor_draw_status_bar(&ab);
        plain = plain_output(&ab);
        ASSERT(strstr(plain, mz_variants[i].badge) != NULL);
        free(plain);
        free_append_buffer(&ab);
    }

    uint8_t nlm[512];
    make_nlm(nlm);
    ASSERT(open_temp_bytes(nlm, sizeof(nlm)));
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "[NLM]") != NULL);
    free(plain);
    free_append_buffer(&ab);

    /* Raw file shows percentage and state flags but no container badge. */
    uint8_t raw[64];
    memset(raw, 0x41, sizeof(raw));
    ASSERT(open_temp_bytes(raw, sizeof(raw)));
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "[R >F]") != NULL);
    ASSERT(strstr(plain, "[ELF]") == NULL);
    ASSERT(strstr(plain, "[PE]") == NULL);
    ASSERT(strstr(plain, "[Raw]") == NULL);
    free(plain);
    free_append_buffer(&ab);

    /* Huge 64-bit file percentage calculation does not overflow. */
    global_cfg.num_bytes = SIZE_MAX;
    global_cfg.cur_byte = SIZE_MAX / 2;
    editor_draw_status_bar(&ab);
    plain = plain_output(&ab);
    ASSERT(strstr(plain, "50%") != NULL);
    free(plain);
    free_append_buffer(&ab);

    cleanup_all();
}

int main(void) {
    printf("test_help:\n");
    RUN_TEST(test_f1_shift_tab_and_mouse_decoding);
    RUN_TEST(test_help_context_selection_and_navigation);
    RUN_TEST(test_help_external_file_parser);
    RUN_TEST(test_mouse_ini_click_mapping_and_wheel);
    RUN_TEST(test_clipboard_osc52_copy_and_sanitize);
    RUN_TEST(test_expanded_status_bar_narrow_and_wide);
    TEST_REPORT();
}
