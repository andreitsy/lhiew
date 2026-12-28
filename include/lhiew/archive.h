#pragma once

#include "lhiew/byte_source.h"

/* The message for an archive; its argument is the name that archive_name returns. */
#define ARCHIVE_NOTICE "%s: unpack it to view its contents"

/* What kind of archive or compressed file this is, such as "ZIP archive";
   NULL for anything else. Reads the leading signature, not the contents. */
const char *archive_name(byteSource *file);
