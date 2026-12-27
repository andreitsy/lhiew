#include "lhiew/byte_source.h"
#include "byte_reader.h"

#include <string.h>

int source_read(byteSource *source, size_t offset, void *bytes, size_t length) {
    if (!byte_span(source->size, offset, length)) {
        memset(bytes, 0, length);
        return 0;
    }
    if (source->read(offset, bytes, length))
        return 1;
    source->failed = 1;
    return 0;
}
