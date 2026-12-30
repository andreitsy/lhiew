#include "lhiew/types.h"
#include "lhiew/terminal.h"
#include "lhiew/editor.h"
#include "lhiew/input.h"
#include "lhiew/macros.h"
#include "lhiew/render.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#ifndef TERMINAL_WRITE
#define TERMINAL_WRITE write
#else
ssize_t TERMINAL_WRITE(int fd, const void *buffer, size_t length);
#endif

#ifndef TERMINAL_TCSETATTR
#define TERMINAL_TCSETATTR tcsetattr
#else
int TERMINAL_TCSETATTR(int fd, int actions, const struct termios *mode);
#endif

/* SIGTTOU stops a background process inside tcsetattr, and the call then fails
   with EINTR once the job is continued. Retry instead of treating a job-control
   stop as a fatal terminal error. */
static int set_terminal_mode(const struct termios *mode) {
    while (TERMINAL_TCSETATTR(STDIN_FILENO, TCSAFLUSH, mode) == -1) {
        if (errno != EINTR)
            return 0;
    }
    return 1;
}

int terminal_write(const char *data, size_t length) {
    while (length) {
        size_t count = length > (size_t)SSIZE_MAX ? (size_t)SSIZE_MAX : length;
        ssize_t written = TERMINAL_WRITE(STDOUT_FILENO, data, count);
        if (written < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (!written) {
            errno = EIO;
            return 0;
        }
        data += (size_t)written;
        length -= (size_t)written;
    }
    return 1;
}

/* Set once the viewer owns the terminal; command-line output is never cleared. */
static int raw_mode;

/* How long a terminal may take to send the rest of a key sequence. */
#define ESCAPE_TIMEOUT_MS 100
static int mouse_active;

static void write_mouse_enable(void) {
    if (!mouse_active && terminal_write("\x1b[?1000h\x1b[?1006h", 16))
        mouse_active = 1;
}

static void write_mouse_disable(void) {
    if (mouse_active || global_cfg.mouse_enabled) {
        (void)terminal_write("\x1b[?1000l\x1b[?1006l", 16);
        mouse_active = 0;
    }
}

void terminal_set_mouse(int enabled) {
    global_cfg.mouse_enabled = enabled ? 1 : 0;
    if (!raw_mode)
        return;
    if (global_cfg.mouse_enabled) {
        write_mouse_enable();
    } else if (mouse_active) {
        (void)terminal_write("\x1b[?1000l\x1b[?1006l", 16);
        mouse_active = 0;
    }
}

int terminal_is_raw(void) {
    return raw_mode;
}

_Noreturn void die_safely(const char *s) {
    int error = errno;
    /* Clearing a failing terminal is best effort; report the original error. */
    if (raw_mode) {
        write_mouse_disable();
        (void)terminal_write("\x1b[2J\x1b[H", 7);
    }
    errno = error;
    perror(s);
    exit(EXIT_FAILURE);
}

void disable_raw_mode(void) {
    if (!set_terminal_mode(&global_cfg.orig_termios))
        die_safely("tcsetattr");
    write_mouse_disable();
    /* Compact/too-small views also hide the cursor. Always restore it. */
    (void)terminal_write("\x1b[m\x1b[?25h", 9);
    if (global_cfg.fp != NULL)
        fclose(global_cfg.fp);
}

/* ISIG stays cleared, so Ctrl-C and Ctrl-Z arrive as ordinary bytes and the
   editor decides what they mean; see terminal_suspend and input.c. */
static void apply_raw_mode(void) {
    struct termios raw = global_cfg.orig_termios;
    raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_oflag &= ~(tcflag_t)OPOST;
    raw.c_cflag |= CS8;
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 1;
    if (!set_terminal_mode(&raw))
        die_safely("tcsetattr");
    raw_mode = 1;
    if (global_cfg.mouse_enabled)
        write_mouse_enable();
}

void enable_raw_mode(void) {
    if (tcgetattr(STDIN_FILENO, &global_cfg.orig_termios) == -1)
        die_safely("tcgetattr");
    atexit(disable_raw_mode);
    apply_raw_mode();
}

void terminal_suspend(void) {
    if (!set_terminal_mode(&global_cfg.orig_termios))
        die_safely("tcsetattr");
    write_mouse_disable();
    /* Hand a cooked terminal and a clean screen back to the shell. */
    (void)terminal_write("\x1b[m\x1b[2J\x1b[H\x1b[?25h", 16);
    /* Default SIGTSTP disposition stops the process here. A stop signal sent
       to an orphaned process group is discarded, so this can also return at
       once; either way the editor continues in raw mode. */
    raise(SIGTSTP);
    apply_raw_mode();
}

static int parse_u32_field(const char **p, char expected_end, uint32_t max_val, uint32_t *out) {
    const char *s = *p;
    if (*s < '0' || *s > '9')
        return 0;
    uint32_t val = 0;
    while (*s >= '0' && *s <= '9') {
        uint32_t digit = (uint32_t)(*s - '0');
        if (val > (max_val - digit) / 10u)
            return 0;
        val = val * 10u + digit;
        s++;
    }
    if (expected_end) {
        if (*s != expected_end)
            return 0;
        s++;
    }
    *p = s;
    *out = val;
    return 1;
}

int terminal_parse_sgr_mouse(const char *seq, int *button, size_t *col,
                             size_t *row, int *release) {
    if (!seq || seq[0] != '<')
        return 0;
    const char *p = seq + 1;
    uint32_t btn = 0, c = 0, r = 0;
    if (!parse_u32_field(&p, ';', 1024u, &btn) ||
        !parse_u32_field(&p, ';', 65535u, &c) ||
        !parse_u32_field(&p, '\0', 65535u, &r))
        return 0;
    if ((*p != 'M' && *p != 'm') || p[1] != '\0')
        return 0;
    if (button)
        *button = (int)btn;
    if (col)
        *col = (size_t)c;
    if (row)
        *row = (size_t)r;
    if (release)
        *release = (*p == 'm') ? 1 : 0;
    return 1;
}

/* Decode the rest of a key sequence after its Escape byte. Returns Escape if none
   follows, or 0 for an unknown sequence, which is consumed in full. */
static int read_escape_key(void) {
    char introducer;
    if (read(STDIN_FILENO, &introducer, 1) != 1) return '\x1b';
    if (introducer == '*')
        return ALT_STAR;
    if (introducer >= '0' && introducer <= '8')
        return ALT_0 + (introducer - '0');
    if (introducer == '-')
        return ALT_MINUS;
    if (introducer == '=')
        return ALT_EQUALS;
    if (introducer == 'm')
        return ALT_M;
    if (introducer == 'M')
        return SHIFT_ALT_M;
    if (introducer == 'n')
        return ALT_N;
    if (introducer == 'N')
        return SHIFT_ALT_N;
    if (introducer == 'i' || introducer == 'I')
        return ALT_I;
    if (introducer == 'p' || introducer == 'P')
        return ALT_P;
    if (introducer == 'b' || introducer == 'B')
        return ALT_B;
    if (introducer == '?')
        return ALT_QUESTION;
    if (introducer == 's')
        return ALT_S;
    if (introducer == 'S')
        return SHIFT_ALT_S;
    if (introducer != '[' && introducer != 'O')
        return 0;
    char seq[32];
    size_t length = 0;
    int overflow = 0;
    char byte;
    do {
        if (read(STDIN_FILENO, &byte, 1) != 1)
            return 0;
        if (length < sizeof(seq) - 1)
            seq[length++] = byte;
        else
            overflow = 1;
    } while ((unsigned char)byte < 0x40 || (unsigned char)byte > 0x7e);
    seq[length] = '\0';
    /* Consume unknown and oversized sequences in full, without stray keys. */
    if (overflow)
        return 0;
    if (introducer == '[' && seq[0] == '<') {
        int btn = 0;
        size_t mcol = 0, mrow = 0;
        int rel = 0;
        if (!terminal_parse_sgr_mouse(seq, &btn, &mcol, &mrow, &rel))
            return 0;
        global_cfg.last_mouse_button = btn;
        global_cfg.last_mouse_col = mcol;
        global_cfg.last_mouse_row = mrow;
        global_cfg.last_mouse_release = rel;
        return MOUSE_EVENT;
    }
    if ((introducer == 'O' && !strcmp(seq, "P")) ||
        (introducer == '[' && (!strcmp(seq, "11~") || !strcmp(seq, "1;1P"))))
        return F1_KEY;
    if ((introducer == '[' && (!strcmp(seq, "1;2P") || !strcmp(seq, "11;2~"))) ||
        (introducer == 'O' && !strcmp(seq, "2P")))
        return SHIFT_F1;
    if ((introducer == '[' && (!strcmp(seq, "1;3P") || !strcmp(seq, "11;3~"))) ||
        (introducer == 'O' && !strcmp(seq, "3P"))) return ALT_F1;
    if ((introducer == 'O' && !strcmp(seq, "Q")) ||
        (introducer == '[' && !strcmp(seq, "12~"))) return F2_KEY;
    if ((introducer == '[' && (!strcmp(seq, "1;2Q") || !strcmp(seq, "12;2~"))) ||
        (introducer == 'O' && !strcmp(seq, "2Q"))) return SHIFT_F2;
    if ((introducer == '[' && (!strcmp(seq, "1;5Q") || !strcmp(seq, "12;5~"))) ||
        (introducer == 'O' && !strcmp(seq, "5Q"))) return CTRL_F2;
    if ((introducer == '[' && (!strcmp(seq, "1;3Q") || !strcmp(seq, "12;3~"))) ||
        (introducer == 'O' && !strcmp(seq, "3Q"))) return ALT_F2;
    if ((introducer == 'O' && !strcmp(seq, "R")) ||
        (introducer == '[' && !strcmp(seq, "13~"))) return F3_KEY;
    if ((introducer == '[' && (!strcmp(seq, "1;2R") || !strcmp(seq, "13;2~"))) ||
        (introducer == 'O' && !strcmp(seq, "2R"))) return SHIFT_F3;
    if ((introducer == '[' && (!strcmp(seq, "1;3R") || !strcmp(seq, "13;3~"))) ||
        (introducer == 'O' && !strcmp(seq, "3R"))) return ALT_F3;
    if ((introducer == 'O' && !strcmp(seq, "S")) ||
        (introducer == '[' && !strcmp(seq, "14~"))) return F4_KEY;
    if ((introducer == '[' && (!strcmp(seq, "1;2S") || !strcmp(seq, "14;2~"))) ||
        (introducer == 'O' && !strcmp(seq, "2S"))) return SHIFT_F4;
    if ((introducer == '[' && (!strcmp(seq, "1;3S") || !strcmp(seq, "14;3~"))) ||
        (introducer == 'O' && !strcmp(seq, "3S"))) return ALT_F4;
    if (introducer == '[') {
        if (!strcmp(seq, "Z")) return SHIFT_TAB;
        if (!strcmp(seq, "15~")) return F5_KEY;
        if (!strcmp(seq, "15;2~") || !strcmp(seq, "15$") || !strcmp(seq, "28~")) return SHIFT_F5;
        if (!strcmp(seq, "15;5~") || !strcmp(seq, "15^")) return CTRL_F5;
        if (!strcmp(seq, "17~")) return F6_KEY;
        if (!strcmp(seq, "17;2~") || !strcmp(seq, "17$") || !strcmp(seq, "29~")) return SHIFT_F6;
        if (!strcmp(seq, "17;3~")) return ALT_F6;
        if (!strcmp(seq, "17;5~") || !strcmp(seq, "17^")) return CTRL_F6;
        if (!strcmp(seq, "18~")) return F7_KEY;
        if (!strcmp(seq, "18;2~") || !strcmp(seq, "31~")) return SHIFT_F7;
        if (!strcmp(seq, "18;5~") || !strcmp(seq, "18^")) return CTRL_F7;
        if (!strcmp(seq, "19~")) return F8_KEY;
        if (!strcmp(seq, "19;3~")) return ALT_F8;
        if (!strcmp(seq, "20~")) return F9_KEY;
        if (!strcmp(seq, "20;3~")) return ALT_F9;
        if (!strcmp(seq, "21~")) return F10_KEY;
        if (!strcmp(seq, "21;5~") || !strcmp(seq, "21^")) return CTRL_F10;
        if (!strcmp(seq, "23~") || !strcmp(seq, "23;1~")) return F11_KEY;
        if (!strcmp(seq, "24~") || !strcmp(seq, "24;1~")) return F12_KEY;
        if (!strcmp(seq, "24;2~") || !strcmp(seq, "24$")) return SHIFT_F12;
        if (!strcmp(seq, "1;5C") || !strcmp(seq, "5C")) return CTRL_RIGHT;
        if (!strcmp(seq, "1;5D") || !strcmp(seq, "5D")) return CTRL_LEFT;
        if (!strcmp(seq, "1;5H") || !strcmp(seq, "1;5~") ||
            !strcmp(seq, "7;5~")) return CTRL_HOME;
        if (!strcmp(seq, "1;5F") || !strcmp(seq, "4;5~") ||
            !strcmp(seq, "8;5~")) return CTRL_END;
        if (!strcmp(seq, "1~") || !strcmp(seq, "7~")) return HOME_KEY;
        if (!strcmp(seq, "4~") || !strcmp(seq, "8~")) return END_KEY;
        if (!strcmp(seq, "1;2A") || !strcmp(seq, "2A")) return SHIFT_UP;
        if (!strcmp(seq, "1;2B") || !strcmp(seq, "2B")) return SHIFT_DOWN;
        if (!strcmp(seq, "27;5;42~") || !strcmp(seq, "42;5u")) return CTRL_STAR;
        if (!strcmp(seq, "27;3;42~") || !strcmp(seq, "42;3u")) return ALT_STAR;
        if (!strcmp(seq, "27;3;109~") || !strcmp(seq, "109;3u")) return ALT_M;
        if (!strcmp(seq, "27;4;77~") || !strcmp(seq, "27;4;109~") ||
            !strcmp(seq, "77;4u") || !strcmp(seq, "109;4u")) return SHIFT_ALT_M;
        if (!strcmp(seq, "27;3;110~") || !strcmp(seq, "110;3u")) return ALT_N;
        if (!strcmp(seq, "27;4;78~") || !strcmp(seq, "27;4;110~") ||
            !strcmp(seq, "78;4u") || !strcmp(seq, "110;4u")) return SHIFT_ALT_N;
        if (!strcmp(seq, "27;3;105~") || !strcmp(seq, "105;3u")) return ALT_I;
        if (!strcmp(seq, "27;3;112~") || !strcmp(seq, "112;3u") ||
            !strcmp(seq, "27;3;80~") || !strcmp(seq, "80;3u")) return ALT_P;
        if (!strcmp(seq, "27;3;98~") || !strcmp(seq, "98;3u") ||
            !strcmp(seq, "27;3;66~") || !strcmp(seq, "66;3u")) return ALT_B;
        if (!strcmp(seq, "27;3;63~") || !strcmp(seq, "63;3u") ||
            !strcmp(seq, "27;4;63~") || !strcmp(seq, "63;4u")) return ALT_QUESTION;
        if (!strcmp(seq, "27;3;115~") || !strcmp(seq, "115;3u")) return ALT_S;
        if (!strcmp(seq, "27;4;83~") || !strcmp(seq, "27;4;115~") ||
            !strcmp(seq, "83;4u") || !strcmp(seq, "115;4u")) return SHIFT_ALT_S;
        /* Ctrl-Minus, Ctrl-Dot, and Ctrl-0..Ctrl-8 via modifyOtherKeys or CSI u. */
        if (length == 8 && !strncmp(seq, "27;5;", 5) && seq[7] == '~' &&
            seq[5] >= '0' && seq[5] <= '9' && seq[6] >= '0' && seq[6] <= '9') {
            int code = (seq[5] - '0') * 10 + (seq[6] - '0');
            if (code == 45) return CTRL_MINUS;
            if (code == 46) return CTRL_DOT;
            if (code >= 48 && code <= 56) return CTRL_0 + (code - 48);
        }
        if (length == 5 && seq[2] == ';' && seq[3] == '5' && seq[4] == 'u' &&
            seq[0] >= '0' && seq[0] <= '9' && seq[1] >= '0' && seq[1] <= '9') {
            int code = (seq[0] - '0') * 10 + (seq[1] - '0');
            if (code == 45) return CTRL_MINUS;
            if (code == 46) return CTRL_DOT;
            if (code >= 48 && code <= 56) return CTRL_0 + (code - 48);
        }
    }
    if (!strcmp(seq, "H")) return HOME_KEY;
    if (!strcmp(seq, "F")) return END_KEY;
    if (!strcmp(seq, "2~")) return INS_KEY;
    if (!strcmp(seq, "3~")) return DEL_KEY;
    if (!strcmp(seq, "5~")) return PAGE_UP;
    if (!strcmp(seq, "6~")) return PAGE_DOWN;
    switch (byte) {
        case 'A': return ARROW_UP;
        case 'B': return ARROW_DOWN;
        case 'C': return ARROW_RIGHT;
        case 'D': return ARROW_LEFT;
    }
    return 0;
}

int terminal_poll_interrupt(int timeout_ms) {
    struct pollfd input = {.fd = STDIN_FILENO, .events = POLLIN};
    int ready = poll(&input, 1, timeout_ms);
    if (ready < 0)
        return errno == EINTR ? 0 : -1;
    char byte = 0;
    if (!ready || !(input.revents & (POLLIN | POLLHUP)))
        return ready ? -1 : 0;
    ssize_t count = read(STDIN_FILENO, &byte, 1);
    if (count == 0)
        return -1;
    if (count < 0)
        return 0;
    /* Arrow and function keys also begin with Escape; only a lone one interrupts. */
    if (byte == '\x1b' && poll(&input, 1, ESCAPE_TIMEOUT_MS) > 0)
        return read_escape_key() == '\x1b' ? '\x1b' : 0;
    return byte == '\x1b' || byte == CTRL_KEY('c') || byte == CTRL_KEY('q')
        ? (unsigned char)byte : 0;
}

/* Wait up to delay_ms milliseconds while polling STDIN_FILENO for an interrupt
   (Escape, Ctrl-Q, or Ctrl-C). Returns the interrupting byte, or 0 to continue. */
static int wait_macro_interrupt(unsigned int delay_ms) {
    struct timespec start;
    int has_clock = delay_ms > 0 && clock_gettime(CLOCK_MONOTONIC, &start) == 0;
    int stdin_eof = 0;

    for (;;) {
        int remaining = 0;
        if (delay_ms > 0) {
            if (!has_clock) {
                remaining = (int)delay_ms;
                delay_ms = 0;
            } else {
                struct timespec now;
                clock_gettime(CLOCK_MONOTONIC, &now);
                int64_t elapsed = (int64_t)(now.tv_sec - start.tv_sec) * 1000 +
                                  (int64_t)(now.tv_nsec - start.tv_nsec) / 1000000;
                if (elapsed >= (int64_t)delay_ms)
                    return 0;
                int64_t left = (int64_t)delay_ms - elapsed;
                remaining = left > 50 ? 50 : (int)left;
            }
        }

        if (!stdin_eof) {
            int interrupt = terminal_poll_interrupt(remaining);
            if (interrupt > 0)
                return interrupt;
            stdin_eof = interrupt < 0;
        } else if (remaining > 0) {
            struct timespec req = {
                .tv_sec = remaining / 1000,
                .tv_nsec = (long)(remaining % 1000) * 1000000L,
            };
            nanosleep(&req, NULL);
        }

        if (delay_ms == 0)
            return 0;
    }
}

int editor_read_key(void) {
    if (macros_is_playing()) {
        unsigned int delay = macros_play_steps() > 0 ? macros_active_delay_ms() : 0;
        int interrupt = wait_macro_interrupt(delay);
        if (interrupt == CTRL_KEY('q') || interrupt == CTRL_KEY('c')) {
            macros_stop();
            return interrupt;
        }
        if (interrupt == '\x1b') {
            macros_stop();
            editor_set_status_message("Macro playback interrupted");
            return 0;
        }
        int macro_key = 0;
        if (macros_next_key(&macro_key)) {
            macros_mark_playback_key();
            return macro_key;
        }
        return 0;
    }
    ssize_t nread;
    char c;
    while ((nread = read(STDIN_FILENO, &c, 1)) != 1) {
        if (nread == -1 && errno != EAGAIN && errno != EINTR)
            die_safely("read");
        /* VTIME wakes us every 100 ms, including while no keys are pressed. */
        if (editor_update_window_size())
            return 0;
    }
    if (c == '\x1b')
        return read_escape_key();
    if (c == 0x1f)
        return CTRL_MINUS;
    return c;
}

int get_cursor_position(size_t *rows, size_t *cols) {
    char buf[32] = {0};
    unsigned int i = 0;
    while (i < sizeof(buf) - 1) {
        if (read(STDIN_FILENO, &buf[i], 1) != 1) break;
        if (buf[i] == 'R') break;
        i++;
    }
    buf[i] = '\0';
    if (buf[0] != '\x1b' || buf[1] != '[') return -1;
    if (sscanf(&buf[2], "%zu;%zu", rows, cols) != 2)
        return -1;
    return 0;
}

int get_window_size(size_t *rows, size_t *cols) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == -1 &&
        ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) == -1) {
        if (!terminal_write("\x1b[999C\x1b[999B\x1b[6n", 16))
            return -1;
        return get_cursor_position(rows, cols);
    }
    *cols = ws.ws_col;
    *rows = ws.ws_row;
    return 0;
}
