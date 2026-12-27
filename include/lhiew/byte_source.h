#pragma once

#include <stddef.h>
#include <stdint.h>

/* Bounded access to bytes that need not all be in memory, such as a file of any
   size. Readers copy the span they need, so they never hold stale pointers. */
typedef struct byteSource {
    size_t size;
    /* Copy a span inside size. Zero, after filling the rest with zeros, if some
       of it cannot be read. */
    int (*read)(size_t offset, void *bytes, size_t length);
    int failed;                  /* Nonzero once a span inside size was unreadable. */
} byteSource;

/* Copy a span; nonzero on success. A span that leaves the source reads as zeros. */
int source_read(byteSource *source, size_t offset, void *bytes, size_t length);
