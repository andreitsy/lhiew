#include "lhiew/types.h"
#include "lhiew/terminal.h"
#include "lhiew/editor.h"

#include <errno.h>
#include <limits.h>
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

_Noreturn void die_safely(const char *s) {
    int error = errno;
    /* Clearing a failing terminal is best effort; report the original error. */
    if (raw_mode)
        (void)terminal_write("\x1b[2J\x1b[H", 7);
    errno = error;
    perror(s);
    exit(EXIT_FAILURE);
}

void disable_raw_mode(void) {
    if (!set_terminal_mode(&global_cfg.orig_termios))
        die_safely("tcsetattr");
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
    /* Hand a cooked terminal and a clean screen back to the shell. */
    (void)terminal_write("\x1b[m\x1b[2J\x1b[H\x1b[?25h", 16);
    /* Default SIGTSTP disposition stops the process here. A stop signal sent
       to an orphaned process group is discarded, so this can also return at
       once; either way the editor continues in raw mode. */
    raise(SIGTSTP);
    apply_raw_mode();
}

int editor_read_key(void) {
    ssize_t nread;
    char c;
    while ((nread = read(STDIN_FILENO, &c, 1)) != 1) {
        if (nread == -1 && errno != EAGAIN && errno != EINTR)
            die_safely("read");
        /* VTIME wakes us every 100 ms, including while no keys are pressed. */
        if (editor_update_window_size())
            return 0;
    }
    if (c == '\x1b') {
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
        if (introducer == '[' &&
            (!strcmp(seq, "1;2P") || !strcmp(seq, "23~") || !strcmp(seq, "11;2~")))
            return SHIFT_F1;
        if ((introducer == 'O' && !strcmp(seq, "Q")) ||
            (introducer == '[' && !strcmp(seq, "12~"))) return F2_KEY;
        if ((introducer == '[' && (!strcmp(seq, "1;5Q") || !strcmp(seq, "12;5~"))) ||
            (introducer == 'O' && !strcmp(seq, "5Q"))) return CTRL_F2;
        if ((introducer == '[' && (!strcmp(seq, "1;3Q") || !strcmp(seq, "12;3~"))) ||
            (introducer == 'O' && !strcmp(seq, "3Q"))) return ALT_F2;
        if ((introducer == 'O' && !strcmp(seq, "R")) ||
            (introducer == '[' && !strcmp(seq, "13~"))) return F3_KEY;
        if ((introducer == 'O' && !strcmp(seq, "S")) ||
            (introducer == '[' && !strcmp(seq, "14~"))) return F4_KEY;
        if (introducer == '[') {
            if (!strcmp(seq, "15~")) return F5_KEY;
            if (!strcmp(seq, "15;5~") || !strcmp(seq, "15^")) return CTRL_F5;
            if (!strcmp(seq, "17~")) return F6_KEY;
            if (!strcmp(seq, "17;3~")) return ALT_F6;
            if (!strcmp(seq, "18~")) return F7_KEY;
            if (!strcmp(seq, "18;2~") || !strcmp(seq, "31~")) return SHIFT_F7;
            if (!strcmp(seq, "18;5~") || !strcmp(seq, "18^")) return CTRL_F7;
            if (!strcmp(seq, "19~")) return F8_KEY;
            if (!strcmp(seq, "19;3~")) return ALT_F8;
            if (!strcmp(seq, "20~")) return F9_KEY;
            if (!strcmp(seq, "21~")) return F10_KEY;
            if (!strcmp(seq, "21;5~") || !strcmp(seq, "21^")) return CTRL_F10;
            if (!strcmp(seq, "24~")) return F12_KEY;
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
            if (!strcmp(seq, "27;3;63~") || !strcmp(seq, "63;3u") ||
                !strcmp(seq, "27;4;63~") || !strcmp(seq, "63;4u")) return ALT_QUESTION;
            if (!strcmp(seq, "27;3;115~") || !strcmp(seq, "115;3u")) return ALT_S;
            if (!strcmp(seq, "27;4;83~") || !strcmp(seq, "27;4;115~") ||
                !strcmp(seq, "83;4u") || !strcmp(seq, "115;4u")) return SHIFT_ALT_S;
        }
        if (!strcmp(seq, "H")) return HOME_KEY;
        if (!strcmp(seq, "F")) return END_KEY;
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
