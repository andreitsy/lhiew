#include "lhiew/types.h"
#include "lhiew/wildcard.h"

#include <string.h>

static unsigned char ascii_lower(unsigned char c) {
    if (c >= 'A' && c <= 'Z') {
        return (unsigned char)(c + ('a' - 'A'));
    }
    return c;
}

static unsigned char ascii_upper(unsigned char c) {
    if (c >= 'a' && c <= 'z') {
        return (unsigned char)(c - ('a' - 'A'));
    }
    return c;
}

static int chars_equal(unsigned char a, unsigned char b, int ignore_case) {
    if (a == b) {
        return 1;
    }
    if (ignore_case) {
        return ascii_lower(a) == ascii_lower(b);
    }
    return 0;
}

static int char_in_range(unsigned char ch, unsigned char lo, unsigned char hi,
                         int ignore_case) {
    if (lo > hi) {
        return 0;
    }
    if (ch >= lo && ch <= hi) {
        return 1;
    }
    if (ignore_case) {
        unsigned char low = ascii_lower(ch);
        unsigned char high = ascii_upper(ch);
        if ((low >= lo && low <= hi) || (high >= lo && high <= hi)) {
            return 1;
        }
    }
    return 0;
}

static int match_char_class(const char *pat, size_t start, size_t end,
                            unsigned char ch, int ignore_case) {
    int negate = 0;
    size_t i = start;

    if (i < end && pat[i] == '!') {
        negate = 1;
        i++;
    }

    int matched = 0;
    while (i < end) {
        unsigned char lo = (unsigned char)pat[i];
        if (i + 2 < end && pat[i + 1] == '-') {
            unsigned char hi = (unsigned char)pat[i + 2];
            if (char_in_range(ch, lo, hi, ignore_case)) {
                matched = 1;
                break;
            }
            i += 3;
        } else {
            if (chars_equal(ch, lo, ignore_case)) {
                matched = 1;
                break;
            }
            i++;
        }
    }

    return negate ? !matched : matched;
}

static int match_atom(const char *pat, size_t pat_len, size_t pi,
                      size_t *next_pi, unsigned char ch, int ignore_case) {
    if (pat[pi] == '?') {
        *next_pi = pi + 1;
        return 1;
    }
    if (pat[pi] == '{') {
        size_t close = pi + 1;
        while (close < pat_len && pat[close] != '}') {
            close++;
        }
        if (close < pat_len) {
            *next_pi = close + 1;
            return match_char_class(pat, pi + 1, close, ch, ignore_case);
        }
        /* Unclosed '{': fall through and match literally. */
    }
    *next_pi = pi + 1;
    return chars_equal(ch, (unsigned char)pat[pi], ignore_case);
}

static int match_core(const char *pat, size_t pat_len,
                      const char *text, size_t text_len, int ignore_case) {
    size_t pi = 0;
    size_t ti = 0;
    size_t star_p = 0;
    size_t star_t = 0;
    int has_star = 0;

    while (ti < text_len) {
        if (pi < pat_len && pat[pi] == '*') {
            while (pi < pat_len && pat[pi] == '*') {
                pi++;
            }
            if (pi == pat_len) {
                return 1;
            }
            has_star = 1;
            star_p = pi;
            star_t = ti;
            continue;
        }
        if (pi < pat_len) {
            size_t next_pi = pi;
            if (match_atom(pat, pat_len, pi, &next_pi,
                           (unsigned char)text[ti], ignore_case)) {
                pi = next_pi;
                ti++;
                continue;
            }
        }
        if (has_star) {
            star_t++;
            ti = star_t;
            pi = star_p;
            continue;
        }
        return 0;
    }

    while (pi < pat_len && pat[pi] == '*') {
        pi++;
    }
    return pi == pat_len;
}

int wildcard_match_n(const char *pattern, size_t pattern_len,
                     const char *text, size_t text_len, int ignore_case) {
    if (!pattern || !text) {
        return 0;
    }

    int negate = 0;
    if (pattern_len > 0 && pattern[0] == '!') {
        negate = 1;
        pattern++;
        pattern_len--;
    }

    int matched = match_core(pattern, pattern_len, text, text_len, ignore_case);
    return negate ? !matched : matched;
}

int wildcard_match(const char *pattern, const char *text, int ignore_case) {
    if (!pattern || !text) {
        return 0;
    }
    return wildcard_match_n(pattern, strlen(pattern),
                            text, strlen(text), ignore_case);
}

int wildcard_has_meta(const char *pattern) {
    if (!pattern || pattern[0] == '\0') {
        return 0;
    }
    if (pattern[0] == '!') {
        return 1;
    }
    for (const char *p = pattern; *p != '\0'; p++) {
        if (*p == '*' || *p == '?' || *p == '{') {
            return 1;
        }
    }
    return 0;
}
