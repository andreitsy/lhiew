#pragma once

#include "lhiew/types.h"

/* Match text against a Hiew wildcard pattern:
   - '?' matches any single character
   - '*' matches zero or more of any character
   - '{ABC}' matches any single character in the set
   - '{A-D}' matches any single character in the inclusive range A..D
   - '{!ABC}' matches any single character not in the set or ranges
   - Leading '!' negates the entire match
   Returns nonzero on match, 0 on mismatch or NULL arguments. */
int wildcard_match(const char *pattern, const char *text, int ignore_case);

/* Length-bounded variant of wildcard_match. */
int wildcard_match_n(const char *pattern, size_t pattern_len,
                     const char *text, size_t text_len, int ignore_case);

/* Returns nonzero if pattern contains Hiew wildcard metacharacters
   ('*', '?', '{', or a leading '!'). Returns 0 for NULL or plain text. */
int wildcard_has_meta(const char *pattern);
