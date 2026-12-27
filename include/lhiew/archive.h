#pragma once

#include <stddef.h>
#include <stdint.h>

/* The message for an archive; its argument is the name that archive_name returns. */
#define ARCHIVE_NOTICE "%s: unpack it to view its contents"

/* What kind of archive or compressed file data starts, such as "ZIP archive";
   NULL for anything else. Reads the leading signature, not the contents. */
const char *archive_name(const uint8_t *data, size_t size);
