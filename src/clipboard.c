#include "lhiew/types.h"
#include "lhiew/clipboard.h"
#include "lhiew/addressing.h"
#include "lhiew/architecture.h"
#include "lhiew/block.h"
#include "lhiew/device.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "lhiew/xlat.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const char B64_TABLE[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t clipboard_format_osc52(const char *text, size_t len,
                              char *out, size_t out_size) {
    if (!out || !out_size)
        return 0;
    out[0] = '\0';
    if ((len && !text) || len > CLIPBOARD_MAX_BYTES)
        return 0;

    static const char prefix[] = "\x1b]52;c;";
    const size_t prefix_len = sizeof(prefix) - 1;
    const size_t suffix_len = 1; /* BEL '\x07' */
    size_t b64_len = ((len + 2) / 3) * 4;
    size_t total = prefix_len + b64_len + suffix_len;
    if (total + 1 > out_size)
        return 0;

    memcpy(out, prefix, prefix_len);
    size_t pos = prefix_len;
    const uint8_t *src = (const uint8_t *)text;

    for (size_t i = 0; i < len; i += 3) {
        size_t rem = len - i;
        uint32_t triple = ((uint32_t)src[i]) << 16;
        if (rem > 1)
            triple |= ((uint32_t)src[i + 1]) << 8;
        if (rem > 2)
            triple |= (uint32_t)src[i + 2];

        out[pos++] = B64_TABLE[(triple >> 18) & 0x3fu];
        out[pos++] = B64_TABLE[(triple >> 12) & 0x3fu];
        out[pos++] = rem > 1 ? B64_TABLE[(triple >> 6) & 0x3fu] : '=';
        out[pos++] = rem > 2 ? B64_TABLE[triple & 0x3fu] : '=';
    }

    out[pos++] = '\x07';
    out[pos] = '\0';
    return pos;
}

static int run_external_copy(char *const argv[], const char *text, size_t len) {
    int pipefd[2];
    if (pipe(pipefd) != 0)
        return 0;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return 0;
    }
    if (pid == 0) {
        close(pipefd[1]);
        if (dup2(pipefd[0], STDIN_FILENO) < 0)
            _exit(127);
        close(pipefd[0]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)dup2(devnull, STDOUT_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO)
                close(devnull);
        }
        execvp(argv[0], argv);
        _exit(127);
    }

    close(pipefd[0]);
    struct sigaction ignore_pipe;
    struct sigaction old_pipe;
    memset(&ignore_pipe, 0, sizeof(ignore_pipe));
    ignore_pipe.sa_handler = SIG_IGN;
    int saved_sig = (sigaction(SIGPIPE, &ignore_pipe, &old_pipe) == 0);

    size_t written = 0;
    int write_ok = 1;
    while (written < len) {
        ssize_t n = write(pipefd[1], text + written, len - written);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            write_ok = 0;
            break;
        }
        if (n == 0) {
            write_ok = 0;
            break;
        }
        written += (size_t)n;
    }
    close(pipefd[1]);
    if (saved_sig)
        (void)sigaction(SIGPIPE, &old_pipe, NULL);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR)
            return 0;
    }
    return write_ok && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static int copy_via_external_tool(const char *text, size_t len) {
    const char *wayland = getenv("WAYLAND_DISPLAY");
    if (wayland && wayland[0]) {
        char cmd[] = "wl-copy";
        char *argv[] = {cmd, NULL};
        if (run_external_copy(argv, text, len))
            return 1;
    }
    const char *display = getenv("DISPLAY");
    if (display && display[0]) {
        char cmd[] = "xclip";
        char opt[] = "-selection";
        char sel[] = "clipboard";
        char *argv[] = {cmd, opt, sel, NULL};
        if (run_external_copy(argv, text, len))
            return 1;
    }
    return 0;
}

int clipboard_copy(const char *text, size_t len) {
    if ((len && !text) || len > CLIPBOARD_MAX_BYTES)
        return 0;

    size_t b64_len = ((len + 2) / 3) * 4;
    size_t needed = 7 + b64_len + 1 + 1;
    char stack_buf[1024];
    char *heap_buf = NULL;
    char *buf = stack_buf;
    size_t buf_size = sizeof(stack_buf);

    if (needed > sizeof(stack_buf)) {
        heap_buf = malloc(needed);
        if (!heap_buf)
            return 0;
        buf = heap_buf;
        buf_size = needed;
    }

    size_t seq_len = clipboard_format_osc52(text, len, buf, buf_size);
    if (!seq_len) {
        free(heap_buf);
        return 0;
    }

    int osc_ok = terminal_write(buf, seq_len);
    free(heap_buf);

    int ext_ok = 0;
    if (global_cfg.clipboard_external)
        ext_ok = copy_via_external_tool(text ? text : "", len);

    return osc_ok || ext_ok;
}

size_t clipboard_format_current_offset(char *out, size_t out_size) {
    if (!out || !out_size)
        return 0;
    out[0] = '\0';

    binaryRegion region;
    int mapped = architecture_region(global_cfg.cur_byte, &region);
    int written = 0;
    if (global_cfg.has_rebase || mapped) {
        uint64_t local = (uint64_t)global_cfg.cur_byte;
        (void)addressing_offset_to_local(global_cfg.cur_byte, &local);
        written = snprintf(out, out_size, ".%" PRIx64, local);
    } else {
        written = snprintf(out, out_size, "0x%zx", global_cfg.cur_byte);
    }

    if (written < 0 || (size_t)written >= out_size) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)written;
}

int clipboard_copy_current_offset(void) {
    char formatted[40];
    size_t len = clipboard_format_current_offset(formatted, sizeof(formatted));
    if (!len) {
        editor_set_status_message("Failed to format current offset");
        return 0;
    }
    if (!clipboard_copy(formatted, len)) {
        editor_set_status_message("Failed to copy offset to clipboard");
        return 0;
    }
    if (formatted[0] == '.') {
        editor_set_status_message("Copied offset 0x%s (%s) to clipboard",
                                  formatted + 1, formatted);
    } else {
        editor_set_status_message("Copied offset %s to clipboard", formatted);
    }
    return 1;
}

static int is_ascii_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

size_t clipboard_sanitize_hex_number(const char *text, size_t len,
                                     char *out, size_t out_size) {
    if (!out || !out_size)
        return 0;
    out[0] = '\0';
    if (!text || !len)
        return 0;

    while (len && is_ascii_space((unsigned char)*text)) {
        text++;
        len--;
    }
    while (len && is_ascii_space((unsigned char)text[len - 1]))
        len--;
    if (!len)
        return 0;

    int has_0x = 0;
    if (len >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        text += 2;
        len -= 2;
        has_0x = 1;
    } else if (text[len - 1] == 'h' || text[len - 1] == 'H') {
        len--;
    }
    if (!len)
        return 0;

    size_t written = 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c == ' ' || c == '\t' || c == '\'' || c == '_' || c == '`')
            continue;
        if (editor_hex_digit(c) < 0) {
            out[0] = '\0';
            return 0;
        }
        if (written + 1 >= out_size) {
            out[0] = '\0';
            return 0;
        }
        out[written++] = (char)c;
    }
    if (!written) {
        out[0] = '\0';
        return 0;
    }
    (void)has_0x;
    out[written] = '\0';
    return written;
}

#define SCREENSHOT_INPUT_MAX 256

static int    info_panel_open_flag;
static char   info_panel_last_msg[sizeof(global_cfg.statusmsg)];
static int    screenshot_prompt_open_flag;
static char   screenshot_input[SCREENSHOT_INPUT_MAX];
static size_t screenshot_input_length;
static int    beep_enabled;

static void append_clipped_sanitized(append_buffer *ab, const char *text, size_t width) {
    size_t len = strlen(text);
    size_t count = len < width ? len : width;
    for (size_t i = 0; i < count; ++i) {
        char ch = (len > width && i + 1 == width)
            ? '~' : xlat_printable_byte((uint8_t)text[i]);
        append_to_buffer(ab, &ch, 1);
    }
}

static int read_free_memory_bytes(uint64_t *bytes_out) {
    FILE *fp = fopen("/proc/meminfo", "r");
    if (!fp)
        return 0;
    char line[128];
    int have_avail = 0;
    int have_free = 0;
    uint64_t avail_kb = 0;
    uint64_t free_kb = 0;
    while (fgets(line, sizeof(line), fp)) {
        unsigned long long kb = 0;
        if (!have_avail && sscanf(line, "MemAvailable: %llu kB", &kb) == 1) {
            avail_kb = (uint64_t)kb;
            have_avail = 1;
        } else if (!have_free && sscanf(line, "MemFree: %llu kB", &kb) == 1) {
            free_kb = (uint64_t)kb;
            have_free = 1;
        }
        if (have_avail && have_free)
            break;
    }
    fclose(fp);
    if (!have_avail && !have_free)
        return 0;
    uint64_t kb_val = have_avail ? avail_kb : free_kb;
    if (kb_val > UINT64_MAX / 1024u)
        kb_val = UINT64_MAX / 1024u;
    if (bytes_out)
        *bytes_out = kb_val * 1024u;
    return 1;
}

void info_panel_open(void) {
    screenshot_prompt_open_flag = 0;
    snprintf(info_panel_last_msg, sizeof(info_panel_last_msg), "%s", global_cfg.statusmsg);
    info_panel_open_flag = 1;
}

void info_panel_close(void) {
    info_panel_open_flag = 0;
}

int info_panel_is_open(void) {
    return info_panel_open_flag;
}

void info_panel_keypress(int key) {
    if (key == '\x1b' || key == '\r' || key == '\n' || key == ALT_I || key == '?')
        info_panel_close();
}

const char *info_panel_message(void) {
    return global_cfg.screencols < 40
        ? "Esc/Enter/? close"
        : "Esc / Enter / Alt-I / ? close | Ctrl-Q quit";
}

void info_panel_draw(append_buffer *ab) {
    char resolved[PATH_MAX];
    const char *path = "[No file]";
    if (global_cfg.filename && global_cfg.filename[0]) {
        if (realpath(global_cfg.filename, resolved))
            path = resolved;
        else
            path = global_cfg.filename;
    }

    char size_human[DEVICE_SIZE_STR_MAX];
    device_format_size((uint64_t)global_cfg.num_bytes, size_human, sizeof(size_human));

    char va_buf[48] = "";
    binaryRegion region;
    if (global_cfg.has_rebase || architecture_region(global_cfg.cur_byte, &region)) {
        uint64_t local = (uint64_t)global_cfg.cur_byte;
        (void)addressing_offset_to_local(global_cfg.cur_byte, &local);
        snprintf(va_buf, sizeof(va_buf), " (.%" PRIx64 ")", local);
    }

    char edit_buf[64];
    if (global_cfg.editing) {
        snprintf(edit_buf, sizeof(edit_buf), "Editing (%zu dirty)", hex_edit_dirty_count());
    } else {
        snprintf(edit_buf, sizeof(edit_buf), "Read-only");
    }

    char block_buf[64];
    size_t bstart = 0, bend = 0;
    if (block_bounds(&bstart, &bend)) {
        snprintf(block_buf, sizeof(block_buf), "0x%zx..0x%zx (%zu B)",
                 bstart, bend, bend - bstart + 1);
    } else {
        snprintf(block_buf, sizeof(block_buf), "none");
    }

    char mem_buf[64];
    uint64_t free_mem = 0;
    if (read_free_memory_bytes(&free_mem)) {
        char mem_human[DEVICE_SIZE_STR_MAX];
        device_format_size(free_mem, mem_human, sizeof(mem_human));
        snprintf(mem_buf, sizeof(mem_buf), "%s free", mem_human);
    } else {
        snprintf(mem_buf, sizeof(mem_buf), "unavailable");
    }

    char line_path[PATH_MAX + 16];
    char line_size[192];
    char line_arch[192];
    char line_state[256];
    char line_mem[128];
    char line_err[sizeof(info_panel_last_msg) + 24];

    snprintf(line_path, sizeof(line_path), "Path: %s", path);
    snprintf(line_size, sizeof(line_size), "Size: %zu bytes (%s) | Cursor: 0x%zx%s",
             global_cfg.num_bytes, size_human, global_cfg.cur_byte, va_buf);
    snprintf(line_arch, sizeof(line_arch), "Format: %s | Arch: %s (%s)",
             architecture_detection_label(), architecture_current_name(),
             architecture_selection_label());
    snprintf(line_state, sizeof(line_state), "Edit: %s | Block: %s | Xlat: %s | Beeps: %s",
             edit_buf, block_buf, xlat_current_name(), beep_enabled ? "On" : "Off");
    snprintf(line_mem, sizeof(line_mem), "Free memory: %s", mem_buf);
    snprintf(line_err, sizeof(line_err), "Last status: %s",
             info_panel_last_msg[0] ? info_panel_last_msg : "(none)");

    const char *lines[] = {
        "File & System Information",
        line_path,
        line_size,
        line_arch,
        line_state,
        line_mem,
        line_err,
    };
    const size_t line_count = sizeof(lines) / sizeof(lines[0]);
    size_t width = global_cfg.screencols;

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (y < line_count)
            append_clipped_sanitized(ab, lines[y], width);
        append_to_buffer(ab, "\r\n", 2);
    }
}

int screenshot_capture_plain(append_buffer *out) {
    if (!out)
        return 0;
    int saved_prompt = screenshot_prompt_open_flag;
    screenshot_prompt_open_flag = 0;

    append_buffer raw = ABUF_INIT;
    editor_draw_screen(&raw);
    screenshot_prompt_open_flag = saved_prompt;

    for (size_t i = 0; i < raw.len; ) {
        unsigned char c = (unsigned char)raw.buffer[i];
        if (c == '\x1b') {
            i++;
            if (i < raw.len && raw.buffer[i] == '[') {
                i++;
                while (i < raw.len) {
                    unsigned char b = (unsigned char)raw.buffer[i++];
                    if (b >= 0x40 && b <= 0x7e)
                        break;
                }
            } else if (i < raw.len && raw.buffer[i] == ']') {
                i++;
                while (i < raw.len) {
                    unsigned char b = (unsigned char)raw.buffer[i++];
                    if (b == '\x07')
                        break;
                    if (b == '\x1b' && i < raw.len && raw.buffer[i] == '\\') {
                        i++;
                        break;
                    }
                }
            } else if (i < raw.len) {
                i++;
            }
            continue;
        }
        if (c == '\r') {
            i++;
            continue;
        }
        append_to_buffer(out, &raw.buffer[i], 1);
        i++;
    }
    if (out->len > 0 && out->buffer[out->len - 1] != '\n')
        append_to_buffer(out, "\n", 1);

    free_append_buffer(&raw);
    return 1;
}

int screenshot_save_to_file(const char *path) {
    if (!path || !path[0]) {
        editor_set_status_message("Screenshot path is empty");
        return 0;
    }
    if (file_is_open_file(path)) {
        editor_set_status_message("%s is the open file", path);
        return 0;
    }

    append_buffer plain = ABUF_INIT;
    if (!screenshot_capture_plain(&plain)) {
        editor_set_status_message("Failed to capture screenshot");
        free_append_buffer(&plain);
        return 0;
    }

    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        editor_set_status_message("Cannot save screenshot to %s: %s", path, strerror(errno));
        free_append_buffer(&plain);
        return 0;
    }

    size_t written = 0;
    int saved_errno = 0;
    while (written < plain.len) {
        ssize_t n = write(fd, plain.buffer + written, plain.len - written);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            saved_errno = errno;
            break;
        }
        if (n == 0) {
            saved_errno = EIO;
            break;
        }
        written += (size_t)n;
    }
    if (close(fd) != 0 && !saved_errno)
        saved_errno = errno;

    if (saved_errno) {
        editor_set_status_message("Cannot save screenshot to %s: %s",
                                  path, strerror(saved_errno));
        free_append_buffer(&plain);
        return 0;
    }

    editor_set_status_message("Saved screenshot (%zu bytes) to %s", plain.len, path);
    free_append_buffer(&plain);
    return 1;
}

int screenshot_copy_to_clipboard(void) {
    append_buffer plain = ABUF_INIT;
    if (!screenshot_capture_plain(&plain)) {
        editor_set_status_message("Failed to capture screenshot");
        free_append_buffer(&plain);
        return 0;
    }

    int ok = clipboard_copy(plain.buffer ? plain.buffer : "", plain.len);
    if (!ok) {
        editor_set_status_message("Failed to copy screenshot to clipboard");
        free_append_buffer(&plain);
        return 0;
    }

    editor_set_status_message("Copied screenshot (%zu bytes) to clipboard", plain.len);
    free_append_buffer(&plain);
    return 1;
}

void screenshot_prompt_open(void) {
    info_panel_open_flag = 0;
    screenshot_prompt_open_flag = 1;
    screenshot_input[0] = '\0';
    screenshot_input_length = 0;
}

void screenshot_prompt_close(void) {
    screenshot_prompt_open_flag = 0;
}

int screenshot_prompt_is_open(void) {
    return screenshot_prompt_open_flag;
}

void screenshot_prompt_keypress(int key) {
    if (key == '\x1b') {
        screenshot_prompt_open_flag = 0;
        editor_set_status_message("Screenshot cancelled");
        return;
    }
    if (key == '\r' || key == '\n') {
        char path[SCREENSHOT_INPUT_MAX];
        size_t start = 0;
        size_t end = screenshot_input_length;
        while (start < end && is_ascii_space((unsigned char)screenshot_input[start]))
            start++;
        while (end > start && is_ascii_space((unsigned char)screenshot_input[end - 1]))
            end--;
        size_t len = end - start;
        if (len >= sizeof(path))
            len = sizeof(path) - 1;
        memcpy(path, screenshot_input + start, len);
        path[len] = '\0';

        screenshot_prompt_open_flag = 0;
        if (!len) {
            editor_set_status_message("Screenshot path is empty");
            return;
        }
        if (len == 1 && path[0] == '*') {
            (void)screenshot_copy_to_clipboard();
            return;
        }
        (void)screenshot_save_to_file(path);
        return;
    }
    int edited = editor_prompt_key(screenshot_input, &screenshot_input_length,
                                   sizeof(screenshot_input), key);
    if (edited < 0)
        editor_set_status_message("Screenshot path is full");
}

void screenshot_prompt_draw(append_buffer *ab) {
    editor_draw_prompt(ab, "Save text screenshot (path or * for clipboard)",
                       screenshot_input, screenshot_input_length,
                       "Enter save/copy | * clipboard | Esc cancel");
}

void screenshot_prompt_place_cursor(append_buffer *ab) {
    size_t width = global_cfg.screencols;
    size_t room = width > 3 ? width - 3 : 0;
    size_t visible = screenshot_input_length > room ? room : screenshot_input_length;
    size_t column = visible + 3;
    if (column > width)
        column = width;
    char pos[64];
    int len = snprintf(pos, sizeof(pos), "\x1b[2;%zuH\x1b[?25h", column);
    if (len > 0)
        append_to_buffer(ab, pos, (size_t)len);
}

const char *screenshot_prompt_message(void) {
    return global_cfg.screencols < 48
        ? "Enter save | * clip | Esc cancel"
        : "Enter save to file | * copy to clipboard | Esc cancel";
}

const char *info_panel_or_screenshot_message(void) {
    return info_panel_open_flag ? info_panel_message() : screenshot_prompt_message();
}

int editor_beep_enabled(void) {
    return beep_enabled;
}

void editor_set_beep(int enabled) {
    beep_enabled = enabled ? 1 : 0;
}

void editor_beep(void) {
    if (beep_enabled && terminal_is_raw())
        (void)terminal_write("\a", 1);
}

void editor_toggle_beep(void) {
    beep_enabled = !beep_enabled;
    if (beep_enabled)
        editor_beep();
    editor_set_status_message(beep_enabled ? "Beeps: on" : "Beeps: off");
}
