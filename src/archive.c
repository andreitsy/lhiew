#include "lhiew/types.h"
#include "lhiew/archive.h"
#include "byte_reader.h"

#include <string.h>

/* Enough for the signature that starts latest, in a tar header. */
#define ARCHIVE_HEADER 512

typedef struct archiveSignature {
    const char *name;
    size_t offset;
    const char *bytes;
    size_t length;
    /* Further header check where the signature alone could match by chance. */
    int (*valid)(const uint8_t *data, size_t size);
} archiveSignature;

static int valid_gzip(const uint8_t *data, size_t size) {
    return size >= 10 && !(data[3] & 0xe0); /* Reserved flags. */
}

static int valid_bzip2(const uint8_t *data, size_t size) {
    /* A block size digit, then the first block or the end of an empty stream. */
    return size >= 10 && data[3] >= '1' && data[3] <= '9' &&
           (!memcmp(data + 4, "1AY&SY", 6) || !memcmp(data + 4, "\x17" "rE8P\x90", 6));
}

static int valid_lzip(const uint8_t *data, size_t size) {
    return size >= 6 && data[4] <= 1; /* Version. */
}

static int valid_compress(const uint8_t *data, size_t size) {
    unsigned bits = size >= 3 ? data[2] & 0x1f : 0;
    return bits >= 9 && bits <= 16 && !(data[2] & 0x60); /* Reserved flags. */
}

static int valid_arj(const uint8_t *data, size_t size) {
    /* The archive header has a bounded length and file type 2. */
    return size >= 11 && read_le16(data + 2) && read_le16(data + 2) <= 2600 && data[10] == 2;
}

static int valid_lha(const uint8_t *data, size_t size) {
    /* The method reads -lh5-, -lhd-, -lzs- and so on. */
    return size >= 21 && (data[4] == 'h' || data[4] == 'z') && data[6] == '-';
}

#define SIGNATURE(name, offset, bytes, valid) {name, offset, bytes, sizeof(bytes) - 1, valid}

static const archiveSignature signatures[] = {
    SIGNATURE("ZIP archive", 0, "PK\x03\x04", NULL),
    SIGNATURE("ZIP archive", 0, "PK\x05\x06", NULL),         /* Empty. */
    SIGNATURE("ZIP archive", 0, "PK\x07\x08", NULL),         /* Split. */
    SIGNATURE("7z archive", 0, "7z\xbc\xaf\x27\x1c", NULL),
    SIGNATURE("RAR archive", 0, "Rar!\x1a\x07", NULL),
    SIGNATURE("CAB archive", 0, "MSCF\0\0\0\0", NULL),
    SIGNATURE("ARJ archive", 0, "\x60\xea", valid_arj),
    SIGNATURE("LHA archive", 2, "-l", valid_lha),
    SIGNATURE("tar archive", 257, "ustar", NULL),
    SIGNATURE("cpio archive", 0, "070701", NULL),
    SIGNATURE("cpio archive", 0, "070702", NULL),
    SIGNATURE("cpio archive", 0, "070707", NULL),
    SIGNATURE("ar archive", 0, "!<arch>\n", NULL),
    SIGNATURE("RPM package", 0, "\xed\xab\xee\xdb", NULL),
    SIGNATURE("gzip compressed file", 0, "\x1f\x8b\x08", valid_gzip),
    SIGNATURE("bzip2 compressed file", 0, "BZh", valid_bzip2),
    SIGNATURE("xz compressed file", 0, "\xfd" "7zXZ\0", NULL),
    SIGNATURE("Zstandard compressed file", 0, "\x28\xb5\x2f\xfd", NULL),
    SIGNATURE("LZ4 compressed file", 0, "\x04\x22\x4d\x18", NULL),
    SIGNATURE("LZ4 compressed file", 0, "\x02\x21\x4c\x18", NULL), /* Legacy frame. */
    SIGNATURE("lzip compressed file", 0, "LZIP", valid_lzip),
    SIGNATURE("lzop compressed file", 0, "\x89LZO\0\r\n\x1a\n", NULL),
    SIGNATURE("compress (.Z) file", 0, "\x1f\x9d", valid_compress),
};

const char *archive_name(byteSource *file) {
    uint8_t data[ARCHIVE_HEADER];
    size_t size = file->size < sizeof(data) ? file->size : sizeof(data);
    source_read(file, 0, data, size);
    for (size_t i = 0; i < sizeof(signatures) / sizeof(signatures[0]); ++i) {
        const archiveSignature *known = &signatures[i];
        if (byte_span(size, known->offset, known->length) &&
            !memcmp(data + known->offset, known->bytes, known->length) &&
            (!known->valid || known->valid(data, size)))
            return known->name;
    }
    return NULL;
}
