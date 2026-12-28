#include "lhiew/types.h"
#include "lhiew/clipboard.h"
#include "lhiew/addressing.h"
#include "lhiew/architecture.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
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
