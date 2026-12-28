#include "lhiew/types.h"
#include "lhiew/device.h"
#include "lhiew/editor.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "byte_reader.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PARTITIONS_PATH           "/proc/partitions"
#define PARTITIONS_READ_MAX       (4u * 1024u * 1024u)
#define JOURNAL_HEADER_SIZE       48u
#define JOURNAL_PATH_MAX_LEN      4096u
#define JOURNAL_RECORD_MAX_LEN    (64u * 1024u * 1024u)
#define JOURNAL_MAX_RECORDS       (1u << 20)

static deviceList menu_devices;
static int        menu_atexit_registered;
static int        write_prompt_from_disasm;
static uint64_t   journal_seq;

/* --- Human-readable binary size formatting (pure integer math) --- */

void device_format_size(uint64_t bytes, char *out, size_t out_size) {
    static const char *const units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    if (!out || !out_size)
        return;
    if (bytes < 1024u) {
        snprintf(out, out_size, "%" PRIu64 " B", bytes);
        return;
    }
    size_t unit = 1;
    uint64_t divisor = 1024u;
    while (unit < 6 && bytes / 1024u >= divisor) {
        divisor *= 1024u;
        unit++;
    }
    uint64_t whole = bytes / divisor;
    uint64_t rem = bytes % divisor;
    uint64_t sub = divisor / 1024u;
    uint64_t tenths = ((rem / sub) * 10u + 512u) / 1024u;
    if (tenths >= 10u) {
        tenths = 0;
        whole++;
        if (whole >= 1024u && unit < 6) {
            whole = 1;
            unit++;
        }
    }
    snprintf(out, out_size, "%" PRIu64 ".%" PRIu64 " %s", whole, tenths, units[unit]);
}

/* --- /proc/partitions parser & enumerator --- */

static int is_space_char(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

static int parse_u64_decimal(const char *s, size_t len, uint64_t *out) {
    if (!s || !len || !out)
        return 0;
    uint64_t val = 0;
    for (size_t i = 0; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9')
            return 0;
        uint64_t digit = (uint64_t)(s[i] - '0');
        if (val > (UINT64_MAX - digit) / 10u)
            return 0;
        val = val * 10u + digit;
    }
    *out = val;
    return 1;
}

static int valid_device_name(const char *name, size_t len) {
    if (!len || len >= DEVICE_NAME_MAX || len + 5u >= DEVICE_PATH_MAX)
        return 0;
    if (name[0] == '/' || name[len - 1] == '/')
        return 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                 c == '.' || c == '/';
        if (!ok)
            return 0;
        if (c == '/' && i + 1 < len && name[i + 1] == '/')
            return 0;
    }
    /* Reject "." or ".." path segments. */
    size_t seg_start = 0;
    for (size_t i = 0; i <= len; ++i) {
        if (i == len || name[i] == '/') {
            size_t seg_len = i - seg_start;
            if ((seg_len == 1 && name[seg_start] == '.') ||
                (seg_len == 2 && name[seg_start] == '.' && name[seg_start + 1] == '.'))
                return 0;
            seg_start = i + 1;
        }
    }
    return 1;
}

static int infer_is_partition(const deviceList *list, const char *name) {
    size_t len = strlen(name);
    for (size_t i = 0; i < list->count; ++i) {
        const char *prev = list->items[i].name;
        size_t plen = strlen(prev);
        if (!plen || plen >= len || strncmp(name, prev, plen) != 0)
            continue;
        const char *suffix = name + plen;
        if (suffix[0] >= '0' && suffix[0] <= '9') {
            int all_digits = 1;
            for (size_t k = 0; suffix[k]; ++k) {
                if (suffix[k] < '0' || suffix[k] > '9') {
                    all_digits = 0;
                    break;
                }
            }
            if (all_digits)
                return 1;
        }
        if (suffix[0] == 'p' && suffix[1] >= '0' && suffix[1] <= '9') {
            int all_digits = 1;
            for (size_t k = 1; suffix[k]; ++k) {
                if (suffix[k] < '0' || suffix[k] > '9') {
                    all_digits = 0;
                    break;
                }
            }
            if (all_digits)
                return 1;
        }
    }
    return 0;
}

static int device_list_push(deviceList *list, const deviceEntry *entry) {
    if (list->count == list->capacity) {
        size_t next_cap = list->capacity ? list->capacity * 2u : 16u;
        if (next_cap < list->capacity || next_cap > SIZE_MAX / sizeof(*list->items))
            return 0;
        deviceEntry *grown = realloc(list->items, next_cap * sizeof(*grown));
        if (!grown)
            return 0;
        list->items = grown;
        list->capacity = next_cap;
    }
    list->items[list->count++] = *entry;
    return 1;
}

void device_list_free(deviceList *list) {
    if (!list)
        return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

int device_list_parse_partitions(const char *text, deviceList *out) {
    if (!text || !out)
        return 0;
    device_list_free(out);

    const char *p = text;
    while (*p) {
        const char *line_start = p;
        while (*p && *p != '\n')
            p++;
        const char *line_end = p;
        if (*p == '\n')
            p++;

        /* Tokenize up to 5 whitespace-separated tokens to reject extra trailing garbage. */
        const char *tok[5];
        size_t tok_len[5];
        size_t ntok = 0;
        const char *q = line_start;
        while (q < line_end && ntok < 5) {
            while (q < line_end && is_space_char(*q))
                q++;
            if (q >= line_end)
                break;
            tok[ntok] = q;
            while (q < line_end && !is_space_char(*q))
                q++;
            tok_len[ntok] = (size_t)(q - tok[ntok]);
            ntok++;
        }

        if (!ntok)
            continue;
        /* Skip header row: "major minor  #blocks  name" */
        if (tok_len[0] == 5 && strncmp(tok[0], "major", 5) == 0)
            continue;
        if (ntok != 4)
            continue;

        uint64_t maj = 0, min = 0, blocks = 0;
        if (!parse_u64_decimal(tok[0], tok_len[0], &maj) || maj > UINT_MAX ||
            !parse_u64_decimal(tok[1], tok_len[1], &min) || min > UINT_MAX ||
            !parse_u64_decimal(tok[2], tok_len[2], &blocks))
            continue;
        if (blocks > UINT64_MAX / 1024u)
            continue;
        if (!valid_device_name(tok[3], tok_len[3]))
            continue;

        deviceEntry entry = {0};
        entry.dev_major = (unsigned int)maj;
        entry.dev_minor = (unsigned int)min;
        entry.blocks_1k = blocks;
        entry.size_bytes = blocks * 1024u;
        memcpy(entry.name, tok[3], tok_len[3]);
        entry.name[tok_len[3]] = '\0';
        snprintf(entry.path, sizeof(entry.path), "/dev/%s", entry.name);
        device_format_size(entry.size_bytes, entry.size_str, sizeof(entry.size_str));
        entry.is_partition = infer_is_partition(out, entry.name);

        if (!device_list_push(out, &entry)) {
            device_list_free(out);
            errno = ENOMEM;
            return 0;
        }
    }
    return 1;
}

int device_enumerate_from_file(const char *proc_path, deviceList *out) {
    if (!out)
        return 0;
    device_list_free(out);
    if (!proc_path || !proc_path[0])
        return 1;

    int fd = open(proc_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 1;

    size_t cap = 4096;
    size_t len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        close(fd);
        errno = ENOMEM;
        return 0;
    }

    for (;;) {
        if (cap - len <= 1) {
            if (cap >= PARTITIONS_READ_MAX) {
                break;
            }
            size_t next_cap = cap * 2u;
            if (next_cap > PARTITIONS_READ_MAX)
                next_cap = PARTITIONS_READ_MAX;
            char *grown = realloc(buf, next_cap);
            if (!grown) {
                free(buf);
                close(fd);
                errno = ENOMEM;
                return 0;
            }
            buf = grown;
            cap = next_cap;
        }
        ssize_t n = read(fd, buf + len, cap - len - 1u);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            free(buf);
            close(fd);
            return 1;
        }
        if (n == 0)
            break;
        len += (size_t)n;
    }
    close(fd);
    buf[len] = '\0';

    int ok = device_list_parse_partitions(buf, out);
    free(buf);
    return ok;
}

int device_enumerate(deviceList *out) {
    return device_enumerate_from_file(PARTITIONS_PATH, out);
}

/* --- Compact Journaled Rollback File --- */

static void write_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void write_le64(uint8_t *p, uint64_t v) {
    write_le32(p, (uint32_t)(v & UINT32_MAX));
    write_le32(p + 4, (uint32_t)(v >> 32));
}

static uint64_t fnv1a_update(uint64_t hash, const void *data, size_t len) {
    const uint8_t *bytes = data;
    for (size_t i = 0; i < len; ++i) {
        hash ^= bytes[i];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static uint64_t journal_checksum(const deviceRollbackJournal *journal) {
    uint64_t hash = UINT64_C(14695981039346656037);
    uint8_t meta[28];
    write_le32(meta + 0, DEVICE_JOURNAL_VERSION);
    write_le64(meta + 4, journal->device_size);
    write_le64(meta + 12, journal->rdev);
    write_le64(meta + 20, (uint64_t)journal->record_count);
    hash = fnv1a_update(hash, meta, sizeof(meta));

    uint32_t path_len = (uint32_t)strnlen(journal->device_path, sizeof(journal->device_path));
    uint8_t plen_buf[4];
    write_le32(plen_buf, path_len);
    hash = fnv1a_update(hash, plen_buf, sizeof(plen_buf));
    hash = fnv1a_update(hash, journal->device_path, path_len);

    for (size_t i = 0; i < journal->record_count; ++i) {
        uint8_t rhdr[12];
        write_le64(rhdr, journal->records[i].offset);
        write_le32(rhdr + 8, journal->records[i].length);
        hash = fnv1a_update(hash, rhdr, sizeof(rhdr));
        hash = fnv1a_update(hash, journal->records[i].original_bytes,
                            journal->records[i].length);
        hash = fnv1a_update(hash, journal->records[i].written_bytes,
                            journal->records[i].length);
    }
    return hash;
}

static int write_all_fd(int fd, const void *buf, size_t len) {
    const uint8_t *p = buf;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            if (!n)
                errno = EIO;
            return 0;
        }
        p += (size_t)n;
        len -= (size_t)n;
    }
    return 1;
}

static int read_exact_fd(int fd, void *buf, size_t len) {
    uint8_t *p = buf;
    while (len) {
        ssize_t n = read(fd, p, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            if (!n)
                errno = EBADMSG;
            return 0;
        }
        p += (size_t)n;
        len -= (size_t)n;
    }
    return 1;
}

static int sync_parent_dir(const char *path) {
    char *dir = strdup(path);
    if (!dir)
        return 0;
    char *slash = strrchr(dir, '/');
    if (!slash)
        strcpy(dir, ".");
    else if (slash == dir)
        slash[1] = '\0';
    else
        *slash = '\0';
    int fd = open(dir, O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    int err = errno;
    free(dir);
    if (fd < 0) {
        errno = err;
        return 0;
    }
    int rc;
    do {
        rc = fsync(fd);
    } while (rc < 0 && errno == EINTR);
    err = errno;
    close(fd);
    errno = err;
    return rc == 0;
}

static int ensure_dir(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0)
        return S_ISDIR(st.st_mode);
    if (mkdir(path, 0700) == 0)
        return 1;
    return errno == EEXIST && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static void resolve_journal_dir(char *dir, size_t dir_size) {
    const char *env = getenv("LHIEW_JOURNAL_DIR");
    if (env && env[0] && ensure_dir(env)) {
        snprintf(dir, dir_size, "%s", env);
        return;
    }
    const char *xdg = getenv("XDG_STATE_HOME");
    if (xdg && xdg[0]) {
        char candidate[384];
        int n = snprintf(candidate, sizeof(candidate), "%s/lhiew", xdg);
        if (n > 0 && (size_t)n < sizeof(candidate) &&
            ensure_dir(xdg) && ensure_dir(candidate)) {
            snprintf(dir, dir_size, "%s", candidate);
            return;
        }
    }
    const char *home = getenv("HOME");
    if (home && home[0]) {
        char p1[384], p2[384], p3[384];
        int n1 = snprintf(p1, sizeof(p1), "%s/.local", home);
        int n2 = snprintf(p2, sizeof(p2), "%s/.local/state", home);
        int n3 = snprintf(p3, sizeof(p3), "%s/.local/state/lhiew", home);
        if (n1 > 0 && (size_t)n1 < sizeof(p1) &&
            n2 > 0 && (size_t)n2 < sizeof(p2) &&
            n3 > 0 && (size_t)n3 < sizeof(p3) &&
            ensure_dir(p1) && ensure_dir(p2) && ensure_dir(p3)) {
            snprintf(dir, dir_size, "%s", p3);
            return;
        }
    }
    snprintf(dir, dir_size, "/tmp");
}

int device_journal_default_path(const char *device_path, char *out, size_t out_size) {
    if (!device_path || !device_path[0] || !out || !out_size) {
        errno = EINVAL;
        return 0;
    }
    char dir[384];
    resolve_journal_dir(dir, sizeof(dir));

    const char *base = device_path;
    if (strncmp(base, "/dev/", 5) == 0 && base[5])
        base += 5;
    else {
        const char *slash = strrchr(base, '/');
        if (slash && slash[1])
            base = slash + 1;
    }

    char clean[64];
    size_t clen = 0;
    for (size_t i = 0; base[i] && clen + 1 < sizeof(clean); ++i) {
        unsigned char c = (unsigned char)base[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_')
            clean[clen++] = (char)c;
        else
            clean[clen++] = '_';
    }
    if (!clen) {
        clean[0] = 'd';
        clean[1] = 'e';
        clean[2] = 'v';
        clen = 3;
    }
    clean[clen] = '\0';

    long long now = (long long)time(NULL);
    long pid = (long)getpid();
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        uint64_t seq = ++journal_seq;
        int n = snprintf(out, out_size, "%s/lhiew-rollback-%s-%lld-%ld-%" PRIu64 ".jrn",
                         dir, clean, now, pid, seq);
        if (n < 0 || (size_t)n >= out_size) {
            errno = ENAMETOOLONG;
            return 0;
        }
        if (access(out, F_OK) != 0)
            return 1;
    }
    errno = EEXIST;
    return 0;
}

int device_journal_write(const char *path, const deviceRollbackJournal *journal) {
    if (!path || !path[0] || !journal) {
        errno = EINVAL;
        return 0;
    }
    if (journal->record_count > JOURNAL_MAX_RECORDS) {
        errno = EINVAL;
        return 0;
    }
    for (size_t i = 0; i < journal->record_count; ++i) {
        const deviceRollbackRecord *rec = &journal->records[i];
        if (!rec->length || rec->length > JOURNAL_RECORD_MAX_LEN ||
            !rec->original_bytes || !rec->written_bytes) {
            errno = EINVAL;
            return 0;
        }
        if (rec->offset > journal->device_size ||
            (uint64_t)rec->length > journal->device_size - rec->offset) {
            errno = EINVAL;
            return 0;
        }
    }

    struct stat existing;
    if (lstat(path, &existing) == 0 && !S_ISREG(existing.st_mode)) {
        errno = EINVAL;
        return 0;
    }

    size_t plen = strlen(path);
    if (plen > SIZE_MAX - sizeof(".tmp.XXXXXX")) {
        errno = ENAMETOOLONG;
        return 0;
    }
    char *tmp = malloc(plen + sizeof(".tmp.XXXXXX"));
    if (!tmp)
        return 0;
    memcpy(tmp, path, plen);
    memcpy(tmp + plen, ".tmp.XXXXXX", sizeof(".tmp.XXXXXX"));

    int fd = mkstemp(tmp);
    if (fd < 0) {
        int err = errno;
        free(tmp);
        errno = err;
        return 0;
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);

    uint8_t header[JOURNAL_HEADER_SIZE];
    memset(header, 0, sizeof(header));
    memcpy(header, DEVICE_JOURNAL_MAGIC, sizeof(DEVICE_JOURNAL_MAGIC));
    write_le32(header + 12, DEVICE_JOURNAL_VERSION);
    write_le64(header + 16, journal->device_size);
    write_le64(header + 24, journal->rdev);
    write_le64(header + 32, (uint64_t)journal->record_count);
    write_le64(header + 40, journal_checksum(journal));

    uint32_t dev_path_len = (uint32_t)strnlen(journal->device_path, sizeof(journal->device_path));
    uint8_t plen_buf[4];
    write_le32(plen_buf, dev_path_len);

    int ok = write_all_fd(fd, header, sizeof(header)) &&
             write_all_fd(fd, plen_buf, sizeof(plen_buf)) &&
             (!dev_path_len || write_all_fd(fd, journal->device_path, dev_path_len));

    for (size_t i = 0; ok && i < journal->record_count; ++i) {
        uint8_t rhdr[12];
        write_le64(rhdr, journal->records[i].offset);
        write_le32(rhdr + 8, journal->records[i].length);
        ok = write_all_fd(fd, rhdr, sizeof(rhdr)) &&
             write_all_fd(fd, journal->records[i].original_bytes, journal->records[i].length) &&
             write_all_fd(fd, journal->records[i].written_bytes, journal->records[i].length);
    }

    if (ok) {
        int rc;
        do {
            rc = fsync(fd);
        } while (rc < 0 && errno == EINTR);
        if (rc != 0)
            ok = 0;
    }

    int err = errno;
    if (close(fd) != 0 && ok) {
        ok = 0;
        err = errno;
    }
    if (ok) {
        if (rename(tmp, path) != 0) {
            ok = 0;
            err = errno;
        }
    }
    if (!ok) {
        unlink(tmp);
    } else if (!sync_parent_dir(path)) {
        ok = 0;
        err = errno;
    }
    free(tmp);
    errno = err;
    return ok;
}

void device_journal_free(deviceRollbackJournal *journal) {
    if (!journal)
        return;
    for (size_t i = 0; i < journal->record_count; ++i) {
        free(journal->records[i].original_bytes);
        free(journal->records[i].written_bytes);
    }
    free(journal->records);
    memset(journal, 0, sizeof(*journal));
}

int device_journal_read(const char *path, deviceRollbackJournal *out) {
    if (!path || !path[0] || !out) {
        errno = EINVAL;
        return 0;
    }
    memset(out, 0, sizeof(*out));

    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return 0;

    struct stat st;
    if (fstat(fd, &st) != 0) {
        int err = errno;
        close(fd);
        errno = err;
        return 0;
    }
    if (!S_ISREG(st.st_mode)) {
        close(fd);
        errno = EINVAL;
        return 0;
    }

    uint8_t header[JOURNAL_HEADER_SIZE];
    if (!read_exact_fd(fd, header, sizeof(header))) {
        int err = errno;
        close(fd);
        errno = err;
        return 0;
    }
    if (memcmp(header, DEVICE_JOURNAL_MAGIC, sizeof(DEVICE_JOURNAL_MAGIC)) != 0 ||
        read_le32(header + 12) != DEVICE_JOURNAL_VERSION) {
        close(fd);
        errno = EBADMSG;
        return 0;
    }

    uint64_t device_size = read_le64(header + 16);
    uint64_t rdev = read_le64(header + 24);
    uint64_t rec_count_u64 = read_le64(header + 32);
    uint64_t expected_crc = read_le64(header + 40);
    if (rec_count_u64 > JOURNAL_MAX_RECORDS || rec_count_u64 > SIZE_MAX) {
        close(fd);
        errno = EBADMSG;
        return 0;
    }

    uint8_t plen_buf[4];
    if (!read_exact_fd(fd, plen_buf, sizeof(plen_buf))) {
        int err = errno;
        close(fd);
        errno = err;
        return 0;
    }
    uint32_t dev_path_len = read_le32(plen_buf);
    if (dev_path_len >= sizeof(out->device_path) || dev_path_len > JOURNAL_PATH_MAX_LEN) {
        close(fd);
        errno = EBADMSG;
        return 0;
    }
    if (dev_path_len && !read_exact_fd(fd, out->device_path, dev_path_len)) {
        int err = errno;
        close(fd);
        errno = err;
        return 0;
    }
    out->device_path[dev_path_len] = '\0';
    out->device_size = device_size;
    out->rdev = rdev;

    size_t rec_count = (size_t)rec_count_u64;
    if (rec_count) {
        out->records = calloc(rec_count, sizeof(*out->records));
        if (!out->records) {
            close(fd);
            errno = ENOMEM;
            return 0;
        }
    }

    for (size_t i = 0; i < rec_count; ++i) {
        uint8_t rhdr[12];
        if (!read_exact_fd(fd, rhdr, sizeof(rhdr))) {
            int err = errno;
            close(fd);
            device_journal_free(out);
            errno = err;
            return 0;
        }
        uint64_t off = read_le64(rhdr);
        uint32_t len = read_le32(rhdr + 8);
        if (!len || len > JOURNAL_RECORD_MAX_LEN ||
            off > device_size || (uint64_t)len > device_size - off) {
            close(fd);
            device_journal_free(out);
            errno = EBADMSG;
            return 0;
        }
        deviceRollbackRecord *record = &out->records[i];
        *record = (deviceRollbackRecord){off, len, malloc(len), malloc(len)};
        out->record_count = i + 1;
        int ok = record->original_bytes && record->written_bytes;
        if (!ok)
            errno = ENOMEM;
        if (!ok || !read_exact_fd(fd, record->original_bytes, len) ||
            !read_exact_fd(fd, record->written_bytes, len)) {
            int err = errno;
            close(fd);
            device_journal_free(out);
            errno = err;
            return 0;
        }
    }

    /* Reject trailing bytes after the declared records. */
    uint8_t extra = 0;
    ssize_t tail;
    do {
        tail = read(fd, &extra, 1);
    } while (tail < 0 && errno == EINTR);
    close(fd);
    if (tail != 0) {
        device_journal_free(out);
        errno = EBADMSG;
        return 0;
    }

    if (journal_checksum(out) != expected_crc) {
        device_journal_free(out);
        errno = EBADMSG;
        return 0;
    }
    return 1;
}

int device_journal_matches_file(const deviceRollbackJournal *journal) {
    if (journal->device_size != (uint64_t)global_cfg.num_bytes) {
        editor_set_status_message("The journal is for a device of %" PRIu64 " bytes, not %zu",
                                  journal->device_size, global_cfg.num_bytes);
        return 0;
    }
    for (size_t i = 0; i < journal->record_count; ++i) {
        const deviceRollbackRecord *record = &journal->records[i];
        uint8_t bytes[4096];
        for (uint32_t done = 0, count; done < record->length; done += count) {
            uint32_t left = record->length - done;
            count = left < sizeof(bytes) ? left : (uint32_t)sizeof(bytes);
            size_t offset = (size_t)record->offset + done;
            if (!file_read(offset, bytes, count)) {
                file_report_error();
                return 0;
            }
            for (uint32_t k = 0; k < count; ++k) {
                if (bytes[k] == record->written_bytes[done + k] ||
                    bytes[k] == record->original_bytes[done + k])
                    continue;
                editor_set_status_message("Offset 0x%zx changed since this save; restore any "
                                          "newer journal first", offset + k);
                return 0;
            }
        }
    }
    return 1;
}

/* --- Interactive Alt-F3 Device Menu --- */

static void cleanup_menu_devices(void) {
    device_list_free(&menu_devices);
}

static void register_menu_cleanup(void) {
    if (!menu_atexit_registered) {
        atexit(cleanup_menu_devices);
        menu_atexit_registered = 1;
    }
}

static void select_current_device_choice(void) {
    global_cfg.device_choice = 0;
    if (!global_cfg.filename)
        return;
    for (size_t i = 0; i < menu_devices.count; ++i) {
        if (strcmp(menu_devices.items[i].path, global_cfg.filename) == 0) {
            global_cfg.device_choice = i;
            break;
        }
    }
}

void device_menu_open(void) {
    register_menu_cleanup();
    (void)device_enumerate(&menu_devices);
    global_cfg.device_menu = 1;
    global_cfg.statusmsg[0] = '\0';
    select_current_device_choice();
}

void device_menu_open_with(const deviceList *list) {
    register_menu_cleanup();
    device_list_free(&menu_devices);
    if (list && list->count) {
        for (size_t i = 0; i < list->count; ++i) {
            if (!device_list_push(&menu_devices, &list->items[i]))
                break;
        }
    }
    global_cfg.device_menu = 1;
    global_cfg.statusmsg[0] = '\0';
    select_current_device_choice();
}

void device_menu_close(void) {
    global_cfg.device_menu = 0;
    device_list_free(&menu_devices);
}

void device_menu_keypress(int key) {
    if (key == '\x1b' || key == ALT_F3) {
        device_menu_close();
        return;
    }
    if (key == '\r' || key == '\n') {
        if (!menu_devices.count || global_cfg.device_choice >= menu_devices.count) {
            editor_set_status_message("No block device selected");
            return;
        }
        const deviceEntry *entry = &menu_devices.items[global_cfg.device_choice];
        char path_copy[DEVICE_PATH_MAX];
        char size_copy[DEVICE_SIZE_STR_MAX];
        snprintf(path_copy, sizeof(path_copy), "%s", entry->path);
        snprintf(size_copy, sizeof(size_copy), "%s", entry->size_str);
        if (!open_file(path_copy)) {
            int err = errno;
            if (err == EACCES || err == EPERM) {
                editor_set_status_message("Permission denied: %s (need root/disk group)",
                                          path_copy);
            } else {
                editor_set_status_message("Cannot open %s: %s", path_copy,
                                          err == EINVAL ? "Not a block device" : strerror(err));
            }
            return;
        }
        global_cfg.cur_byte = 0;
        global_cfg.rowoff = 0;
        switch_mode();
        device_menu_close();
        editor_set_status_message("Opened %s (%s)", path_copy, size_copy);
        return;
    }
    size_t prev = global_cfg.device_choice;
    global_cfg.device_choice = editor_menu_choice(global_cfg.device_choice,
                                                  menu_devices.count, key);
    if (global_cfg.device_choice != prev)
        global_cfg.statusmsg[0] = '\0';
}

static void append_sanitized(append_buffer *ab, const char *text, size_t width) {
    size_t length = strlen(text);
    for (size_t i = 0; i < length && i < width; ++i) {
        unsigned char byte = (unsigned char)text[i];
        char cell = (byte >= 32 && byte < 127) ? (char)byte : '?';
        if (i + 1 == width && length > width)
            cell = '~';
        append_to_buffer(ab, &cell, 1);
    }
}

void device_menu_draw(append_buffer *ab) {
    size_t count = menu_devices.count;
    size_t visible = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t choice = global_cfg.device_choice;
    if (count && choice >= count)
        choice = count - 1;
    size_t first = choice / visible * visible;

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            char title[160];
            if (!count) {
                snprintf(title, sizeof(title), "Devices 0");
            } else if (global_cfg.screencols >= 52) {
                snprintf(title, sizeof(title),
                         "Devices %zu/%zu | Block devices (/proc/partitions)",
                         choice + 1, count);
            } else {
                snprintf(title, sizeof(title), "Devices %zu/%zu", choice + 1, count);
            }
            append_sanitized(ab, title, global_cfg.screencols);
        } else if (!count && y == 1) {
            append_sanitized(ab, "  No block devices found in /proc/partitions",
                             global_cfg.screencols);
        } else if (first + y - 1 < count) {
            size_t idx = first + y - 1;
            const deviceEntry *entry = &menu_devices.items[idx];
            char line[256];
            if (global_cfg.screencols >= 52) {
                snprintf(line, sizeof(line), "%c %-18s %10s  %3u:%-3u %s",
                         idx == choice ? '>' : ' ',
                         entry->path, entry->size_str,
                         entry->dev_major, entry->dev_minor,
                         entry->is_partition ? "part" : "disk");
            } else {
                snprintf(line, sizeof(line), "%c %s %s",
                         idx == choice ? '>' : ' ',
                         entry->path, entry->size_str);
            }
            if (idx == choice)
                append_to_buffer(ab, "\x1b[7m", 4);
            append_sanitized(ab, line, global_cfg.screencols);
            if (idx == choice)
                append_to_buffer(ab, "\x1b[m", 3);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

const char *device_menu_message(void) {
    return global_cfg.screencols < 52
        ? "Enter open | Esc cancel"
        : "Up/Down j/k | PgUp/PgDn | Enter open | Esc cancel | ^Q quit";
}

/* --- Interactive Block-Device Write Confirmation Prompt --- */

void device_write_prompt_open(int from_disasm) {
    write_prompt_from_disasm = from_disasm;
    global_cfg.device_write_prompt = 1;
    global_cfg.statusmsg[0] = '\0';
}

void device_write_prompt_keypress(int key) {
    if (key == '\x1b' || key == 'n' || key == 'N') {
        global_cfg.device_write_prompt = 0;
        global_cfg.device_write_confirmed = 0;
        editor_set_status_message("Block device editing cancelled");
        return;
    }
    if (key == 'y' || key == 'Y') {
        global_cfg.device_write_prompt = 0;
        global_cfg.device_write_confirmed = 1;
        if (hex_edit_begin()) {
            global_cfg.edit_ascii = 0;
            global_cfg.edit_nibble = 0;
            global_cfg.edit_from_disasm = write_prompt_from_disasm;
            if (global_cfg.cur_byte == global_cfg.num_bytes && global_cfg.num_bytes)
                global_cfg.cur_byte--;
            editor_change_mode(HEX_MODE);
        } else {
            global_cfg.device_write_confirmed = 0;
        }
    }
}

void device_write_prompt_draw(append_buffer *ab) {
    char size_str[DEVICE_SIZE_STR_MAX];
    device_format_size((uint64_t)global_cfg.num_bytes, size_str, sizeof(size_str));
    char dev_line[160];
    snprintf(dev_line, sizeof(dev_line), "Device: %s (%s)",
             global_cfg.filename ? global_cfg.filename : "(none)", size_str);
    const char *lines[4] = {
        "WARNING: Direct block device editing",
        dev_line,
        "No full-disk .backup; edits write a rollback journal before save.",
        "Press 'y' to confirm direct writes, or Esc/n to cancel.",
    };
    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (y < 4)
            append_sanitized(ab, lines[y], global_cfg.screencols);
        append_to_buffer(ab, "\r\n", 2);
    }
}

const char *device_write_prompt_message(void) {
    return global_cfg.screencols < 44
        ? "y confirm | n/Esc cancel"
        : "y confirm block-device editing | n or Esc cancel";
}
