#include "lhiew/types.h"
#include "lhiew/block_ops.h"
#include "byte_reader.h"
#include "file_state.h"
#include "lhiew/addressing.h"
#include "lhiew/analysis.h"
#include "lhiew/architecture.h"
#include "lhiew/block.h"
#include "lhiew/bookmarks.h"
#include "lhiew/clipboard.h"
#include "lhiew/color_markers.h"
#include "lhiew/crypt.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/file_backup.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/names.h"
#include "lhiew/render.h"
#include "lhiew/text_layout.h"
#include "lhiew/terminal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/xattr.h>
#endif
#include <unistd.h>

#define BLOCK_OPS_CHUNK_SIZE   16384u
#define BLOCK_OPS_REBUILD_CHUNK (64u * 1024u)

#if defined(__GNUC__) || defined(__clang__)
#define BLOCK_OPS_PRINTF __attribute__((format(printf, 3, 4)))
#else
#define BLOCK_OPS_PRINTF
#endif

BLOCK_OPS_PRINTF static int set_error(char *errbuf, size_t errbuf_size,
                                      const char *fmt, ...) {
    if (errbuf && errbuf_size > 0) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(errbuf, errbuf_size, fmt, ap);
        va_end(ap);
    }
    return 0;
}

static size_t copy_nop(uint8_t *out, size_t capacity,
                       const uint8_t *bytes, size_t len) {
    if (!out || capacity < len)
        return 0;
    memcpy(out, bytes, len);
    return len;
}

size_t block_ops_nop_bytes(architectureId arch, int big_endian,
                           uint8_t *out, size_t capacity) {
    switch (arch) {
        case ARCH_X86: {
            static const uint8_t nop[] = {0x90};
            return copy_nop(out, capacity, nop, sizeof(nop));
        }
        case ARCH_AARCH64: {
            static const uint8_t nop[] = {0x1f, 0x20, 0x03, 0xd5};
            return copy_nop(out, capacity, nop, sizeof(nop));
        }
        case ARCH_ARM: {
            static const uint8_t nop_le[] = {0x00, 0xf0, 0x20, 0xe3};
            static const uint8_t nop_be[] = {0xe3, 0x20, 0xf0, 0x00};
            return copy_nop(out, capacity, big_endian ? nop_be : nop_le, 4);
        }
        case ARCH_THUMB: {
            static const uint8_t nop_le[] = {0x00, 0xbf};
            static const uint8_t nop_be[] = {0xbf, 0x00};
            return copy_nop(out, capacity, big_endian ? nop_be : nop_le, 2);
        }
        case ARCH_RISCV32:
        case ARCH_RISCV64: {
            static const uint8_t nop[] = {0x13, 0x00, 0x00, 0x00};
            return copy_nop(out, capacity, nop, sizeof(nop));
        }
        case ARCH_MIPS32:
        case ARCH_MIPS64:
        case ARCH_TMS320C64X: {
            static const uint8_t nop[] = {0x00, 0x00, 0x00, 0x00};
            return copy_nop(out, capacity, nop, sizeof(nop));
        }
        case ARCH_PPC32:
        case ARCH_PPC64: {
            static const uint8_t nop_le[] = {0x00, 0x00, 0x00, 0x60};
            static const uint8_t nop_be[] = {0x60, 0x00, 0x00, 0x00};
            return copy_nop(out, capacity, big_endian ? nop_be : nop_le, 4);
        }
        case ARCH_SPARC32:
        case ARCH_SPARC64: {
            static const uint8_t nop[] = {0x01, 0x00, 0x00, 0x00};
            return copy_nop(out, capacity, nop, sizeof(nop));
        }
        case ARCH_SYSTEMZ: {
            static const uint8_t nop[] = {0x07, 0x00};
            return copy_nop(out, capacity, nop, sizeof(nop));
        }
        case ARCH_M68K: {
            static const uint8_t nop[] = {0x4e, 0x71};
            return copy_nop(out, capacity, nop, sizeof(nop));
        }
        case ARCH_SH: {
            static const uint8_t nop_le[] = {0x09, 0x00};
            static const uint8_t nop_be[] = {0x00, 0x09};
            return copy_nop(out, capacity, big_endian ? nop_be : nop_le, 2);
        }
        case ARCH_EBPF: {
            static const uint8_t nop[] = {0xbf, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
            return copy_nop(out, capacity, nop, sizeof(nop));
        }
        case ARCH_TRICORE: {
            static const uint8_t nop[] = {0x00, 0x00};
            return copy_nop(out, capacity, nop, sizeof(nop));
        }
        case ARCH_XCORE: {
            static const uint8_t nop[] = {0xec, 0x77};
            return copy_nop(out, capacity, nop, sizeof(nop));
        }
        case ARCH_M680X: {
            static const uint8_t nop[] = {0x12};
            return copy_nop(out, capacity, nop, sizeof(nop));
        }
        case ARCH_MOS65XX: {
            static const uint8_t nop[] = {0xea};
            return copy_nop(out, capacity, nop, sizeof(nop));
        }
        case ARCH_UNKNOWN:
        default:
            return 0;
    }
}

/* Apply repeating XOR key to buf[0..len) starting at phase *key_pos. */
static void apply_xor_stream(uint8_t *buf, size_t len,
                             const uint8_t *key, size_t key_len,
                             size_t *key_pos) {
    if (!key || !key_len || !len)
        return;
    size_t pos = *key_pos;
    size_t done = 0;
    while (done < len) {
        if (pos == 0) {
            size_t take = len - done;
            crypt_xor_bytes(buf + done, take, key, key_len);
            pos = take % key_len;
            done += take;
        } else {
            size_t tail = key_len - pos;
            size_t take = (len - done) < tail ? (len - done) : tail;
            crypt_xor_bytes(buf + done, take, key + pos, tail);
            pos = (pos + take) % key_len;
            done += take;
        }
    }
    *key_pos = pos;
}

static int write_all_fd(int fd, const uint8_t *buf, size_t len,
                        int append, size_t file_offset) {
    size_t written_total = 0;
    while (written_total < len) {
        size_t left = len - written_total;
        size_t step = left > (size_t)SSIZE_MAX ? (size_t)SSIZE_MAX : left;
        ssize_t n;
        do {
            if (append) {
                n = write(fd, buf + written_total, step);
            } else {
                n = pwrite(fd, buf + written_total, step,
                           (off_t)(file_offset + written_total));
            }
        } while (n < 0 && errno == EINTR);
        if (n < 0)
            return 0;
        if (n == 0) {
            errno = EIO;
            return 0;
        }
        written_total += (size_t)n;
    }
    return 1;
}

static int read_all_pread(int fd, uint8_t *buf, size_t len, size_t file_offset) {
    size_t done = 0;
    while (done < len) {
        size_t left = len - done;
        size_t step = left > (size_t)SSIZE_MAX ? (size_t)SSIZE_MAX : left;
        ssize_t n;
        do {
            n = pread(fd, buf + done, step, (off_t)(file_offset + done));
        } while (n < 0 && errno == EINTR);
        if (n < 0)
            return 0;
        if (n == 0) {
            errno = EIO;
            return 0;
        }
        done += (size_t)n;
    }
    return 1;
}

int block_ops_put(size_t offset, size_t length,
                  const char *output_path, size_t dest_offset, int append,
                  const uint8_t *xor_key, size_t xor_len,
                  char *errbuf, size_t errbuf_size) {
    if (!output_path || !output_path[0])
        return set_error(errbuf, errbuf_size, "missing output path");
    if (xor_len > 0 && !xor_key)
        return set_error(errbuf, errbuf_size, "invalid XOR key");
    if (!global_cfg.fp)
        return set_error(errbuf, errbuf_size, "no file is open");
    if (!byte_span(global_cfg.num_bytes, offset, length))
        return set_error(errbuf, errbuf_size,
                         "range at 0x%zx (%zu bytes) exceeds file size 0x%zx",
                         offset, length, global_cfg.num_bytes);
    if (!append) {
        if (dest_offset > (size_t)INT64_MAX || length > (size_t)INT64_MAX - dest_offset)
            return set_error(errbuf, errbuf_size, "destination offset overflow");
    }

    if (file_is_open_file(output_path))
        return set_error(errbuf, errbuf_size, "'%s' is the open file", output_path);
    int flags = O_WRONLY | O_CREAT | O_CLOEXEC | (append ? O_APPEND : 0);
    int fd = open(output_path, flags, 0666);
    if (fd < 0)
        return set_error(errbuf, errbuf_size, "cannot open '%s': %s",
                         output_path, strerror(errno));

    uint8_t *buf = malloc(BLOCK_OPS_CHUNK_SIZE);
    if (!buf) {
        close(fd);
        return set_error(errbuf, errbuf_size, "out of memory");
    }

    size_t done = 0;
    size_t key_pos = 0;
    int ok = 1;
    while (done < length) {
        size_t remaining = length - done;
        size_t chunk = remaining < BLOCK_OPS_CHUNK_SIZE ? remaining : BLOCK_OPS_CHUNK_SIZE;
        if (!file_read(offset + done, buf, chunk)) {
            set_error(errbuf, errbuf_size, "cannot read active file at 0x%zx", offset + done);
            ok = 0;
            break;
        }
        if (xor_key && xor_len > 0)
            apply_xor_stream(buf, chunk, xor_key, xor_len, &key_pos);
        if (!write_all_fd(fd, buf, chunk, append, dest_offset + done)) {
            set_error(errbuf, errbuf_size, "cannot write '%s': %s",
                      output_path, strerror(errno));
            ok = 0;
            break;
        }
        done += chunk;
    }

    free(buf);
    if (close(fd) != 0 && ok) {
        return set_error(errbuf, errbuf_size, "cannot close '%s': %s",
                         output_path, strerror(errno));
    }
    return ok;
}

int block_ops_get(const char *input_path, size_t src_offset, size_t max_length,
                  size_t dst_offset, const uint8_t *xor_key, size_t xor_len,
                  size_t *bytes_staged, char *errbuf, size_t errbuf_size) {
    if (bytes_staged)
        *bytes_staged = 0;
    if (!input_path || !input_path[0])
        return set_error(errbuf, errbuf_size, "missing input path");
    if (xor_len > 0 && !xor_key)
        return set_error(errbuf, errbuf_size, "invalid XOR key");
    if (!global_cfg.fp || !global_cfg.num_bytes)
        return set_error(errbuf, errbuf_size, "open a non-empty regular file first");
    if (dst_offset >= global_cfg.num_bytes)
        return set_error(errbuf, errbuf_size,
                         "destination offset 0x%zx is at or past end of file 0x%zx",
                         dst_offset, global_cfg.num_bytes);

    int fd = open(input_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return set_error(errbuf, errbuf_size, "cannot open '%s': %s",
                         input_path, strerror(errno));

    struct stat st;
    if (fstat(fd, &st) != 0) {
        int err = errno;
        close(fd);
        return set_error(errbuf, errbuf_size, "cannot inspect '%s': %s",
                         input_path, strerror(err));
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0) {
        close(fd);
        return set_error(errbuf, errbuf_size, "'%s' is not a regular file", input_path);
    }

    uint64_t src_size_u64 = (uint64_t)st.st_size;
    if ((uint64_t)src_offset >= src_size_u64) {
        close(fd);
        return set_error(errbuf, errbuf_size,
                         "source offset 0x%zx is at or past end of '%s'",
                         src_offset, input_path);
    }

    uint64_t src_avail_u64 = src_size_u64 - (uint64_t)src_offset;
    size_t dst_avail = global_cfg.num_bytes - dst_offset;
    size_t to_copy = src_avail_u64 < (uint64_t)dst_avail
        ? (size_t)src_avail_u64 : dst_avail;
    if (max_length > 0 && max_length < to_copy)
        to_copy = max_length;

    if (to_copy == 0) {
        close(fd);
        return set_error(errbuf, errbuf_size, "no bytes to import");
    }

    if (!hex_edit_begin()) {
        close(fd);
        return set_error(errbuf, errbuf_size, "%s", global_cfg.statusmsg);
    }

    uint8_t *buf = malloc(BLOCK_OPS_CHUNK_SIZE);
    if (!buf) {
        close(fd);
        return set_error(errbuf, errbuf_size, "out of memory");
    }

    size_t done = 0;
    size_t key_pos = 0;
    int ok = 1;
    hex_edit_group_begin();
    while (done < to_copy) {
        size_t remaining = to_copy - done;
        size_t chunk = remaining < BLOCK_OPS_CHUNK_SIZE ? remaining : BLOCK_OPS_CHUNK_SIZE;
        if (!read_all_pread(fd, buf, chunk, src_offset + done)) {
            set_error(errbuf, errbuf_size, "cannot read '%s': %s",
                      input_path, strerror(errno));
            ok = 0;
            break;
        }
        if (xor_key && xor_len > 0)
            apply_xor_stream(buf, chunk, xor_key, xor_len, &key_pos);
        hexPatch patch = {dst_offset + done, buf, chunk};
        if (!hex_edit_patch(&patch, 1)) {
            set_error(errbuf, errbuf_size, "%s", global_cfg.statusmsg);
            ok = 0;
            break;
        }
        done += chunk;
    }

    hex_edit_group_end(ok);
    free(buf);
    close(fd);
    if (ok && bytes_staged)
        *bytes_staged = done;
    return ok;
}

int block_ops_fill_pattern(size_t offset, size_t length,
                           const uint8_t *pattern, size_t pattern_len,
                           char *errbuf, size_t errbuf_size) {
    if (!pattern || pattern_len == 0)
        return set_error(errbuf, errbuf_size, "empty fill pattern");
    if (!global_cfg.fp)
        return set_error(errbuf, errbuf_size, "no file is open");
    if (!byte_span(global_cfg.num_bytes, offset, length))
        return set_error(errbuf, errbuf_size,
                         "range at 0x%zx (%zu bytes) exceeds file size 0x%zx",
                         offset, length, global_cfg.num_bytes);
    if (length == 0)
        return 1;

    if (!hex_edit_begin())
        return set_error(errbuf, errbuf_size, "%s", global_cfg.statusmsg);

    uint8_t *buf = malloc(BLOCK_OPS_CHUNK_SIZE);
    if (!buf)
        return set_error(errbuf, errbuf_size, "out of memory");

    size_t done = 0;
    size_t pat_pos = 0;
    int ok = 1;
    hex_edit_group_begin();
    while (done < length) {
        size_t remaining = length - done;
        size_t chunk = remaining < BLOCK_OPS_CHUNK_SIZE ? remaining : BLOCK_OPS_CHUNK_SIZE;
        for (size_t i = 0; i < chunk; ++i) {
            buf[i] = pattern[pat_pos++];
            if (pat_pos == pattern_len)
                pat_pos = 0;
        }
        hexPatch patch = {offset + done, buf, chunk};
        if (!hex_edit_patch(&patch, 1)) {
            set_error(errbuf, errbuf_size, "%s", global_cfg.statusmsg);
            ok = 0;
            break;
        }
        done += chunk;
    }

    hex_edit_group_end(ok);
    free(buf);
    return ok;
}

int block_ops_fill_nop(size_t offset, size_t length,
                       architectureId arch, int big_endian,
                       char *errbuf, size_t errbuf_size) {
    uint8_t nop[BLOCK_OPS_NOP_MAX];
    size_t nop_len = block_ops_nop_bytes(arch, big_endian, nop, sizeof(nop));
    if (nop_len == 0)
        return set_error(errbuf, errbuf_size, "no NOP encoding for current architecture");
    return block_ops_fill_pattern(offset, length, nop, nop_len, errbuf, errbuf_size);
}

size_t block_ops_instruction_nop(size_t length, uint8_t out[BLOCK_OPS_NOP_MAX],
                                 char *errbuf, size_t errbuf_size) {
    static const uint8_t compressed_nop[] = {0x01, 0x00};
    if (!length) {
        set_error(errbuf, errbuf_size, "no instruction");
        return 0;
    }
    if ((global_cfg.architecture == ARCH_RISCV32 || global_cfg.architecture == ARCH_RISCV64) &&
        length == sizeof(compressed_nop))
        return copy_nop(out, BLOCK_OPS_NOP_MAX, compressed_nop, sizeof(compressed_nop));
    size_t size = block_ops_nop_bytes(global_cfg.architecture, global_cfg.big_endian,
                                      out, BLOCK_OPS_NOP_MAX);
    if (!size) {
        set_error(errbuf, errbuf_size, "no NOP encoding for current architecture");
    } else if (length % size) {
        set_error(errbuf, errbuf_size, "a NOP takes %zu bytes, but %zu are here", size, length);
        return 0;
    }
    return size;
}

int block_ops_nop_instruction(size_t offset, size_t length,
                              char *errbuf, size_t errbuf_size) {
    uint8_t nop[BLOCK_OPS_NOP_MAX];
    size_t size = block_ops_instruction_nop(length, nop, errbuf, errbuf_size);
    return size && block_ops_fill_pattern(offset, length, nop, size, errbuf, errbuf_size);
}

static uint64_t splitmix64_next(uint64_t *state) {
    uint64_t z = (*state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static void fill_prng(uint8_t *buf, size_t len, uint64_t *state) {
    size_t i = 0;
    while (i < len) {
        uint64_t v = splitmix64_next(state);
        for (unsigned b = 0; b < 8 && i < len; ++b)
            buf[i++] = (uint8_t)(v >> (b * 8u));
    }
}

static int fill_urandom(int fd, uint8_t *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t n;
        do {
            n = read(fd, buf + done, len - done);
        } while (n < 0 && errno == EINTR);
        if (n <= 0)
            return 0;
        done += (size_t)n;
    }
    return 1;
}

int block_ops_fill_random(size_t offset, size_t length,
                          int seeded, uint64_t seed,
                          char *errbuf, size_t errbuf_size) {
    if (!global_cfg.fp)
        return set_error(errbuf, errbuf_size, "no file is open");
    if (!byte_span(global_cfg.num_bytes, offset, length))
        return set_error(errbuf, errbuf_size,
                         "range at 0x%zx (%zu bytes) exceeds file size 0x%zx",
                         offset, length, global_cfg.num_bytes);
    if (length == 0)
        return 1;

    if (!hex_edit_begin())
        return set_error(errbuf, errbuf_size, "%s", global_cfg.statusmsg);

    uint8_t *buf = malloc(BLOCK_OPS_CHUNK_SIZE);
    if (!buf)
        return set_error(errbuf, errbuf_size, "out of memory");

    int urandom_fd = -1;
    uint64_t prng_state = seed;
    if (!seeded) {
        urandom_fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (urandom_fd < 0) {
            prng_state = (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 32) ^
                         (uint64_t)(uintptr_t)&offset;
        }
    }

    size_t done = 0;
    int ok = 1;
    hex_edit_group_begin();
    while (done < length) {
        size_t remaining = length - done;
        size_t chunk = remaining < BLOCK_OPS_CHUNK_SIZE ? remaining : BLOCK_OPS_CHUNK_SIZE;
        if (urandom_fd >= 0) {
            if (!fill_urandom(urandom_fd, buf, chunk)) {
                close(urandom_fd);
                urandom_fd = -1;
                prng_state = (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 32) ^ done;
                fill_prng(buf, chunk, &prng_state);
            }
        } else {
            fill_prng(buf, chunk, &prng_state);
        }
        hexPatch patch = {offset + done, buf, chunk};
        if (!hex_edit_patch(&patch, 1)) {
            set_error(errbuf, errbuf_size, "%s", global_cfg.statusmsg);
            ok = 0;
            break;
        }
        done += chunk;
    }

    hex_edit_group_end(ok);
    if (urandom_fd >= 0)
        close(urandom_fd);
    free(buf);
    return ok;
}

/* --- Formatted block export (Shift-F4 / print-block) --- */

static int write_all_seq(int fd, const uint8_t *buf, size_t len) {
    return write_all_fd(fd, buf, len, 1, 0);
}

/* Where printed rows go: a file, or memory for the clipboard. */
typedef struct exportOutput {
    int fd;                      /* -1 for the clipboard. */
    append_buffer ab;
    int io_error;
    int too_long;                /* The rows do not fit in the clipboard. */
} exportOutput;

/* Pass on the rows collected so far. Returns zero to stop printing. */
static int export_flush(exportOutput *out, int last) {
    if (out->fd < 0) {
        out->too_long = out->ab.len > CLIPBOARD_MAX_BYTES;
        return !out->too_long;
    }
    if (!out->ab.len || (!last && out->ab.len < BLOCK_OPS_REBUILD_CHUNK))
        return 1;
    if (!write_all_seq(out->fd, (const uint8_t *)out->ab.buffer, out->ab.len)) {
        out->io_error = errno;
        return 0;
    }
    out->ab.len = 0;
    return 1;
}

typedef struct exportDisasmCtx {
    exportOutput *out;
    size_t end;
    int ok;
} exportDisasmCtx;

static int export_disasm_visit(const disassemblerRow *row, void *context) {
    exportDisasmCtx *ctx = context;
    append_buffer *ab = &ctx->out->ab;
    if (row->start_byte > ctx->end)
        return 0;
    const char *sym = names_get_symbol(row->start_byte);
    if (sym) {
        append_to_buffer(ab, sym, strlen(sym));
        append_to_buffer(ab, ":\n", 2);
    }
    draw_instruction(ab, row, NO_CURSOR);
    const char *cmt = names_get_comment(row->start_byte);
    if (cmt) {
        append_to_buffer(ab, " ; ", 3);
        append_to_buffer(ab, cmt, strlen(cmt));
    }
    append_to_buffer(ab, "\n", 1);
    ctx->ok = export_flush(ctx->out, 0);
    return ctx->ok && row->end_byte <= ctx->end;
}

static int export_hex_rows(exportOutput *out, size_t pos, size_t end) {
    if (global_cfg.screencols < editor_offset_width() + 9)
        global_cfg.screencols = 80;
    size_t overhead = editor_offset_width() + 5;     /* Depends on the width. */
    size_t cols = global_cfg.screencols > overhead
        ? (global_cfg.screencols - overhead) / 4 : 16;
    if (cols >= 4)
        cols -= cols % 4;
    if (!cols)
        cols = 1;
    global_cfg.cur_screencols = cols;
    for (size_t remaining = end - pos + 1; remaining;) {
        size_t take = remaining < cols ? remaining : cols;
        draw_hex_at(&out->ab, pos, take, NO_CURSOR);
        append_to_buffer(&out->ab, "\n", 1);
        pos += take;
        remaining -= take;
        if (!export_flush(out, 0))
            return 0;
    }
    return 1;
}

static int export_text_rows(exportOutput *out, size_t pos, size_t end) {
    if (!global_cfg.screencols)
        global_cfg.screencols = 80;
    size_t cols = global_cfg.screencols;
    int varying = text_rows_vary();
    if (varying && text_rows_scroll())
        global_cfg.screencols = SIZE_MAX;   /* Print long lines in full. */
    for (size_t remaining = end - pos + 1; remaining;) {
        size_t row = cols;
        if (varying)
            row = text_row_end(pos, end + 1) - pos;
        size_t take = remaining < row ? remaining : row;
        draw_text_at(&out->ab, pos, take);
        append_to_buffer(&out->ab, "\n", 1);
        pos += take;
        remaining -= take;
        if (!export_flush(out, 0))
            return 0;
    }
    return 1;
}

static int export_rows(exportOutput *out, size_t start, size_t end, editorMode mode) {
    size_t saved_cols = global_cfg.screencols;
    size_t saved_cur_cols = global_cfg.cur_screencols;
    size_t saved_col_offset = global_cfg.text_col_offset;
    global_cfg.text_col_offset = 0;
    int ok;
    if (mode == HEX_MODE) {
        ok = export_hex_rows(out, start, end);
    } else if (mode == DISASSEMBLER_MODE) {
        if (global_cfg.screencols < 256)
            global_cfg.screencols = 256;
        exportDisasmCtx ctx = {.out = out, .end = end, .ok = 1};
        disassemble_from(start, export_disasm_visit, &ctx);
        ok = ctx.ok;
    } else {
        ok = export_text_rows(out, start, end);
    }
    global_cfg.screencols = saved_cols;
    global_cfg.cur_screencols = saved_cur_cols;
    global_cfg.text_col_offset = saved_col_offset;
    return ok && export_flush(out, 1);
}

static int export_check(size_t start, size_t end, editorMode mode) {
    if (!global_cfg.fp || !global_cfg.num_bytes) {
        editor_set_status_message("Open a non-empty regular file first");
        return 0;
    }
    if (start > end || end >= global_cfg.num_bytes) {
        editor_set_status_message("Invalid export range 0x%zx..0x%zx", start, end);
        return 0;
    }
    if (mode != HEX_MODE && mode != DISASSEMBLER_MODE && mode != TEXT_MODE) {
        editor_set_status_message("Invalid export mode");
        return 0;
    }
    return !global_cfg.editing || hex_edit_check_file();
}

static void export_report(size_t start, size_t end, editorMode mode, const char *where) {
    size_t len = end - start + 1;
    editor_set_status_message("Printed %zu byte%s (%s) to %s", len, len == 1 ? "" : "s",
                              mode == DISASSEMBLER_MODE ? "ASM" : mode == HEX_MODE ? "HEX" : "TEXT",
                              where);
}

int block_ops_export_formatted(size_t start, size_t end, editorMode mode,
                               const char *output_path) {
    if (!output_path || !output_path[0]) {
        editor_set_status_message("Missing output path");
        return 0;
    }
    if (!export_check(start, end, mode))
        return 0;
    if (file_is_open_file(output_path)) {
        editor_set_status_message("Cannot export formatted block over the open file");
        return 0;
    }

    int fd = open(output_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0) {
        editor_set_status_message("Cannot open '%s': %s", output_path, strerror(errno));
        return 0;
    }

    file_refresh();
    exportOutput out = {.fd = fd, .ab = ABUF_INIT};
    int ok = export_rows(&out, start, end, mode);
    free_append_buffer(&out.ab);
    if (close(fd) != 0 && ok) {
        out.io_error = errno;
        ok = 0;
    }
    if (!ok) {
        editor_set_status_message("Cannot write '%s': %s", output_path, strerror(out.io_error));
        return 0;
    }
    if (file_report_error())
        return 0;
    export_report(start, end, mode, output_path);
    return 1;
}

int block_ops_copy_formatted(size_t start, size_t end, editorMode mode) {
    if (!export_check(start, end, mode))
        return 0;
    file_refresh();
    exportOutput out = {.fd = -1, .ab = ABUF_INIT};
    int ok = export_rows(&out, start, end, mode);
    if (file_report_error()) {
        ok = 0;
    } else if (out.too_long) {
        editor_set_status_message("Block too long for the clipboard: over %d KiB of text",
                                  CLIPBOARD_MAX_BYTES / 1024);
    } else if (ok && !clipboard_copy(out.ab.buffer, out.ab.len)) {
        editor_set_status_message("Failed to copy the block to the clipboard");
        ok = 0;
    }
    free_append_buffer(&out.ab);
    if (ok)
        export_report(start, end, mode, "the clipboard");
    return ok;
}

/* --- Transactional bounded-memory file rebuilding (Delete/Insert/Copy/Move) --- */

typedef enum rebuildSegKind {
    REBUILD_SEG_COPY = 0,
    REBUILD_SEG_ZEROS = 1,
    REBUILD_SEG_DUPLICATE = 2,  /* Like COPY, but marks stay with the original bytes. */
} rebuildSegKind;

typedef struct rebuildSegment {
    rebuildSegKind kind;
    size_t src_offset;
    size_t length;
} rebuildSegment;

#define REBUILD_SEG_MAX 4

static int marks_unsaved;           /* The last rebuild could not update a sidecar. */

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
    int error = errno;
    free(dir);
    if (fd < 0) {
        errno = error;
        return 0;
    }
    int rc;
    do {
        rc = fsync(fd);
    } while (rc < 0 && errno == EINTR);
    error = errno;
    close(fd);
    errno = error;
    return rc == 0;
}

static int open_verified_rw(struct stat *out_opened) {
    if (!global_cfg.fp || !global_cfg.filename) {
        editor_set_status_message("Open a regular file first");
        return -1;
    }
    if (hex_edit_dirty_count() > 0) {
        editor_set_status_message("Unsaved hex edits pending; save (F9) or discard first");
        return -1;
    }
    struct stat viewed, named, opened;
    if (fstat(fileno(global_cfg.fp), &viewed) != 0 ||
        stat(global_cfg.filename, &named) != 0) {
        editor_set_status_message("Cannot inspect file: %s", strerror(errno));
        return -1;
    }
    if (!S_ISREG(viewed.st_mode) || viewed.st_size < 0 ||
        (uintmax_t)viewed.st_size != global_cfg.num_bytes) {
        editor_set_status_message("File size changed; reopen before modifying");
        return -1;
    }
    if (!file_same_version(&viewed, &named)) {
        editor_set_status_message("File changed externally; reopen before modifying");
        return -1;
    }
    if (!(viewed.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH))) {
        editor_set_status_message("File is read-only");
        return -1;
    }
    int fd = open(global_cfg.filename, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        editor_set_status_message("Cannot modify file: %s", strerror(errno));
        return -1;
    }
    if (fstat(fd, &opened) != 0 || !file_same_version(&viewed, &opened)) {
        close(fd);
        editor_set_status_message("File changed externally; reopen before modifying");
        return -1;
    }
    if (out_opened)
        *out_opened = opened;
    return fd;
}

int block_ops_can_modify(void) {
    int fd = open_verified_rw(NULL);
    if (fd < 0)
        return 0;
    close(fd);
    return 1;
}

/* Move everything that refers to a file offset along with its bytes. Marks on
   deleted bytes go away. */
static int move_stored_offsets(const rebuildSegment *segs, size_t seg_count) {
    offsetSpan spans[REBUILD_SEG_MAX];
    size_t count = 0, to = 0;
    for (size_t i = 0; i < seg_count; to += segs[i++].length)
        if (segs[i].kind == REBUILD_SEG_COPY && segs[i].length)
            spans[count++] = (offsetSpan){segs[i].src_offset, to, segs[i].length};
    bookmarks_remap(spans, count);
    addressing_jump_remap(spans, count);
    int instruction_search = global_cfg.search_disasm;
    analysis_reset_file_state();
    global_cfg.search_disasm = instruction_search;
    int names_saved = names_remap(spans, count);
    return color_markers_remap(spans, count) && names_saved;
}

static void refresh_after_rebuild(size_t new_cur_byte) {
    int manual = global_cfg.architecture_manual;
    architectureSpec spec = {global_cfg.architecture, global_cfg.disassembler_mode,
                             global_cfg.big_endian};
    architecture_detect_file();
    if (manual) {
        global_cfg.architecture = spec.id;
        global_cfg.disassembler_mode = spec.x86_mode;
        global_cfg.big_endian = spec.big_endian;
        global_cfg.architecture_manual = 1;
    }
    block_clear();
    global_cfg.disasm_sync_active = 0;
    disassembler_clear_cache();
    global_cfg.cur_byte = new_cur_byte <= global_cfg.num_bytes ? new_cur_byte : global_cfg.num_bytes;
    switch_mode();
    if (global_cfg.rowoff > global_cfg.cy)
        global_cfg.rowoff = global_cfg.cy;
}

/* The new file takes the place of the old one, so give it the same owner, mode and
   extended attributes. Refuse if that fails: another owner with the old mode could
   turn a set-user-ID program into one that runs as root. */
static int copy_ownership(int from, int to, const struct stat *source) {
    struct stat created;
    if (fstat(to, &created) != 0)
        return 0;
    if ((created.st_uid != source->st_uid || created.st_gid != source->st_gid) &&
        fchown(to, source->st_uid, source->st_gid) != 0)
        return 0;
    if (fchmod(to, source->st_mode & 07777) != 0)
        return 0;
#ifdef __linux__
    ssize_t length = flistxattr(from, NULL, 0);
    if (length <= 0)
        return length == 0 || errno == ENOTSUP;
    char *names = malloc((size_t)length);
    if (!names)
        return 0;
    length = flistxattr(from, names, (size_t)length);
    int ok = length >= 0;
    for (ssize_t i = 0; ok && i < length; i += (ssize_t)strlen(names + i) + 1) {
        ssize_t size = fgetxattr(from, names + i, NULL, 0);
        void *value = size > 0 ? malloc((size_t)size) : NULL;
        ok = size >= 0 && (!size || value) &&
             (!size || fgetxattr(from, names + i, value, (size_t)size) == size) &&
             fsetxattr(to, names + i, value, (size_t)size, 0) == 0;
        /* Security labels are the system's to set, and it has set them already. */
        if (!ok && !strncmp(names + i, "security.", 9))
            ok = 1;
        int error = errno;
        free(value);
        errno = error;
    }
    int error = errno;
    free(names);
    errno = error;
    return ok;
#else
    (void)from;
    return 1;
#endif
}

/* follow_bytes moves names, comments, color marks and bookmarks with their bytes;
   pass zero when no byte changes its offset. */
static int rebuild_file_from_segments(const rebuildSegment *segs, size_t seg_count,
                                      size_t new_cur_byte, int follow_bytes) {
    struct stat opened, after_backup, named, before_rename;
    marks_unsaved = 0;
    int rw_fd = open_verified_rw(&opened);
    if (rw_fd < 0)
        return 0;
    /* A rename gives this name a new inode, which would leave the other names of a
       hard-linked file on the old contents. */
    if (opened.st_nlink > 1) {
        close(rw_fd);
        editor_set_status_message("File has %ju hard links; copy it before resizing",
                                  (uintmax_t)opened.st_nlink);
        return 0;
    }

    if (!file_backup_ensure(global_cfg.filename, rw_fd)) {
        int saved_errno = errno;
        close(rw_fd);
        editor_set_status_message("Cannot create safe .backup: %s; operation refused",
                                  strerror(saved_errno));
        return 0;
    }
    if (fstat(rw_fd, &after_backup) != 0 || stat(global_cfg.filename, &named) != 0 ||
        !file_same_version(&opened, &after_backup) || !file_same_extent(&after_backup, &named)) {
        close(rw_fd);
        editor_set_status_message("File changed during backup; reopen before modifying");
        return 0;
    }

    if (global_cfg.editing) {
        hex_edit_cancel();
        if (global_cfg.editing) {
            close(rw_fd);
            return 0;
        }
    }

    /* Replace the file that a symbolic link names, not the link. */
    char *target = realpath(global_cfg.filename, NULL);
    if (!target) {
        int err = errno;
        close(rw_fd);
        editor_set_status_message("Cannot resolve file name: %s", strerror(err));
        return 0;
    }
    size_t name_len = strlen(target);
    static const char suffix[] = ".lhiew.tmp.XXXXXX";
    char *tmp_path = malloc(name_len + sizeof(suffix));
    uint8_t *buf = malloc(BLOCK_OPS_REBUILD_CHUNK);
    if (!tmp_path || !buf) {
        free(target);
        free(tmp_path);
        free(buf);
        close(rw_fd);
        editor_set_status_message("Out of memory");
        return 0;
    }
    memcpy(tmp_path, target, name_len);
    memcpy(tmp_path + name_len, suffix, sizeof(suffix));

    int tmp_fd = mkstemp(tmp_path);
    if (tmp_fd < 0) {
        int err = errno;
        free(target);
        free(tmp_path);
        free(buf);
        close(rw_fd);
        editor_set_status_message("Cannot create temporary file: %s", strerror(err));
        return 0;
    }
    (void)fcntl(tmp_fd, F_SETFD, FD_CLOEXEC);

    int io_err = 0;
    int ok = copy_ownership(rw_fd, tmp_fd, &opened);
    if (!ok)
        io_err = errno;
    for (size_t i = 0; i < seg_count && ok; ++i) {
        const rebuildSegment *seg = &segs[i];
        size_t done = 0;
        if (seg->kind == REBUILD_SEG_ZEROS && seg->length > 0) {
            size_t zlen = seg->length < BLOCK_OPS_REBUILD_CHUNK
                ? seg->length : BLOCK_OPS_REBUILD_CHUNK;
            memset(buf, 0, zlen);
        }
        while (done < seg->length) {
            size_t remaining = seg->length - done;
            size_t chunk = remaining < BLOCK_OPS_REBUILD_CHUNK
                ? remaining : BLOCK_OPS_REBUILD_CHUNK;
            if (seg->kind != REBUILD_SEG_ZEROS) {
                if (!read_all_pread(rw_fd, buf, chunk, seg->src_offset + done)) {
                    io_err = errno;
                    ok = 0;
                    break;
                }
            }
            if (!write_all_seq(tmp_fd, buf, chunk)) {
                io_err = errno;
                ok = 0;
                break;
            }
            done += chunk;
        }
    }

    free(buf);

    if (ok) {
        int rc;
        do {
            rc = fsync(tmp_fd);
        } while (rc < 0 && errno == EINTR);
        if (rc != 0) {
            io_err = errno;
            ok = 0;
        }
    }
    if (close(tmp_fd) != 0 && ok) {
        io_err = errno;
        ok = 0;
    }
    if (!ok) {
        unlink(tmp_path);
        free(target);
        free(tmp_path);
        close(rw_fd);
        editor_set_status_message("Failed to rebuild file: %s", strerror(io_err));
        return 0;
    }

    if (fstat(rw_fd, &before_rename) != 0 || stat(global_cfg.filename, &named) != 0 ||
        !file_same_version(&opened, &before_rename) || !file_same_extent(&before_rename, &named)) {
        unlink(tmp_path);
        free(target);
        free(tmp_path);
        close(rw_fd);
        editor_set_status_message("File changed externally; operation aborted");
        return 0;
    }

    if (rename(tmp_path, target) != 0) {
        int err = errno;
        unlink(tmp_path);
        free(target);
        free(tmp_path);
        close(rw_fd);
        editor_set_status_message("Cannot replace file: %s", strerror(err));
        return 0;
    }
    free(tmp_path);
    close(rw_fd);

    int dir_synced = sync_parent_dir(target);
    int sync_err = errno;
    free(target);

    int new_fd = open(global_cfg.filename, O_RDONLY | O_CLOEXEC);
    FILE *new_fp = new_fd >= 0 ? fdopen(new_fd, "rb") : NULL;
    if (!new_fp) {
        int err = errno;
        if (new_fd >= 0)
            close(new_fd);
        editor_set_status_message("Replaced file, but cannot reopen: %s", strerror(err));
        return 0;
    }
    if (global_cfg.fp)
        fclose(global_cfg.fp);
    global_cfg.fp = new_fp;

    if (!reload_file_in_editor()) {
        editor_set_status_message("Cannot reload file: %s", strerror(errno));
        return 0;
    }
    file_refresh();
    if (follow_bytes)
        marks_unsaved = !move_stored_offsets(segs, seg_count);
    refresh_after_rebuild(new_cur_byte);

    if (!dir_synced) {
        editor_set_status_message("Warning: parent directory fsync failed: %s",
                                  strerror(sync_err));
        return 0;
    }
    return 1;
}

__attribute__((format(printf, 1, 2)))
static void report_rebuild(const char *format, ...) {
    char message[sizeof(global_cfg.statusmsg)];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    editor_set_status_message("%s%s", message,
                              marks_unsaved ? "; cannot update .names or .cmarkers" : "");
}

int block_ops_delete_range(size_t start, size_t end) {
    if (!global_cfg.fp || !global_cfg.filename) {
        editor_set_status_message("Open a regular file first");
        return 0;
    }
    if (hex_edit_dirty_count() > 0) {
        editor_set_status_message("Unsaved hex edits pending; save (F9) or discard first");
        return 0;
    }
    if (!global_cfg.num_bytes || start > end || end >= global_cfg.num_bytes) {
        editor_set_status_message("Invalid delete range 0x%zx..0x%zx", start, end);
        return 0;
    }
    size_t len = end - start + 1;
    size_t tail = global_cfg.num_bytes - (end + 1);
    rebuildSegment segs[2] = {
        {REBUILD_SEG_COPY, 0, start},
        {REBUILD_SEG_COPY, end + 1, tail},
    };
    if (!rebuild_file_from_segments(segs, 2, start, 1))
        return 0;
    report_rebuild("Deleted %zu byte%s at %zx (size %zu)",
                              len, len == 1 ? "" : "s", start, global_cfg.num_bytes);
    return 1;
}

int block_ops_insert_zeros(size_t offset, size_t count) {
    if (!global_cfg.fp || !global_cfg.filename) {
        editor_set_status_message("Open a regular file first");
        return 0;
    }
    if (hex_edit_dirty_count() > 0) {
        editor_set_status_message("Unsaved hex edits pending; save (F9) or discard first");
        return 0;
    }
    if (count == 0) {
        editor_set_status_message("Insert count must be positive");
        return 0;
    }
    if (offset > global_cfg.num_bytes) {
        editor_set_status_message("Insert offset 0x%zx exceeds file size 0x%zx",
                                  offset, global_cfg.num_bytes);
        return 0;
    }
    if (count > SIZE_MAX - global_cfg.num_bytes ||
        (uint64_t)global_cfg.num_bytes > (uint64_t)INT64_MAX - (uint64_t)count) {
        editor_set_status_message("Resulting file size overflow");
        return 0;
    }
    rebuildSegment segs[3] = {
        {REBUILD_SEG_COPY, 0, offset},
        {REBUILD_SEG_ZEROS, 0, count},
        {REBUILD_SEG_COPY, offset, global_cfg.num_bytes - offset},
    };
    if (!rebuild_file_from_segments(segs, 3, offset, 1))
        return 0;
    report_rebuild("Inserted %zu NUL byte%s at %zx (size %zu)",
                              count, count == 1 ? "" : "s", offset, global_cfg.num_bytes);
    return 1;
}

int block_ops_copy_range(size_t start, size_t end, size_t dest, int insert) {
    if (!global_cfg.fp || !global_cfg.filename) {
        editor_set_status_message("Open a regular file first");
        return 0;
    }
    if (hex_edit_dirty_count() > 0) {
        editor_set_status_message("Unsaved hex edits pending; save (F9) or discard first");
        return 0;
    }
    size_t n = global_cfg.num_bytes;
    if (!n || start > end || end >= n) {
        editor_set_status_message("Invalid copy range 0x%zx..0x%zx", start, end);
        return 0;
    }
    size_t len = end - start + 1;
    rebuildSegment segs[3];
    if (insert) {
        if (dest > n) {
            editor_set_status_message("Destination offset 0x%zx exceeds file size 0x%zx",
                                      dest, n);
            return 0;
        }
        if (len > SIZE_MAX - n || (uint64_t)n > (uint64_t)INT64_MAX - (uint64_t)len) {
            editor_set_status_message("Resulting file size overflow");
            return 0;
        }
        segs[0] = (rebuildSegment){REBUILD_SEG_COPY, 0, dest};
        segs[1] = (rebuildSegment){REBUILD_SEG_DUPLICATE, start, len};
        segs[2] = (rebuildSegment){REBUILD_SEG_COPY, dest, n - dest};
    } else {
        if (!byte_span(n, dest, len)) {
            editor_set_status_message("Destination 0x%zx (%zu bytes) exceeds size 0x%zx (use Insert)",
                                      dest, len, n);
            return 0;
        }
        segs[0] = (rebuildSegment){REBUILD_SEG_COPY, 0, dest};
        segs[1] = (rebuildSegment){REBUILD_SEG_COPY, start, len};
        segs[2] = (rebuildSegment){REBUILD_SEG_COPY, dest + len, n - (dest + len)};
    }
    if (!rebuild_file_from_segments(segs, 3, dest, insert))
        return 0;
    report_rebuild("Copied %zu byte%s to %zx (%s, size %zu)",
                              len, len == 1 ? "" : "s", dest,
                              insert ? "insert" : "overwrite", global_cfg.num_bytes);
    return 1;
}

size_t block_ops_move_landing(size_t start, size_t end, size_t dest) {
    if (dest <= start)
        return dest;
    return dest > end ? dest - (end - start + 1) : start;
}

int block_ops_move_range(size_t start, size_t end, size_t dest, int insert) {
    if (!global_cfg.fp || !global_cfg.filename) {
        editor_set_status_message("Open a regular file first");
        return 0;
    }
    if (hex_edit_dirty_count() > 0) {
        editor_set_status_message("Unsaved hex edits pending; save (F9) or discard first");
        return 0;
    }
    size_t n = global_cfg.num_bytes;
    if (!n || start > end || end >= n) {
        editor_set_status_message("Invalid move range 0x%zx..0x%zx", start, end);
        return 0;
    }
    size_t len = end - start + 1;
    if (insert ? dest > n : !byte_span(n, dest, len)) {
        editor_set_status_message("Destination 0x%zx (%zu bytes) exceeds file size 0x%zx%s",
                                  dest, len, n, insert ? "" : " (use Insert)");
        return 0;
    }
    size_t landing = block_ops_move_landing(start, end, dest);
    if (insert ? landing == start : dest == start) {
        if (!block_ops_can_modify())
            return 0;
        block_clear();
        global_cfg.cur_byte = start;
        switch_mode();
        editor_set_status_message("Block already at %zx", start);
        return 1;
    }
    /* What stays is the file without the block and without the bytes it covers. */
    size_t resume = insert ? dest : dest + len;
    rebuildSegment segs[4];
    if (dest < start) {
        size_t between = resume < start ? start - resume : 0;
        segs[0] = (rebuildSegment){REBUILD_SEG_COPY, 0, dest};
        segs[1] = (rebuildSegment){REBUILD_SEG_COPY, start, len};
        segs[2] = (rebuildSegment){REBUILD_SEG_COPY, resume, between};
        segs[3] = (rebuildSegment){REBUILD_SEG_COPY, end + 1, n - (end + 1)};
    } else {
        size_t between = dest > end ? dest - (end + 1) : 0;
        segs[0] = (rebuildSegment){REBUILD_SEG_COPY, 0, start};
        segs[1] = (rebuildSegment){REBUILD_SEG_COPY, end + 1, between};
        segs[2] = (rebuildSegment){REBUILD_SEG_COPY, start, len};
        segs[3] = (rebuildSegment){REBUILD_SEG_COPY, resume, n - resume};
    }
    if (!rebuild_file_from_segments(segs, 4, landing, 1))
        return 0;
    report_rebuild("Moved %zu byte%s to %zx (%s, size %zu)",
                              len, len == 1 ? "" : "s", landing,
                              insert ? "insert" : "overwrite", global_cfg.num_bytes);
    return 1;
}

/* --- Interactive prompts (F2 PutBlk, Ctrl-F2 GetBlk, Alt-F2 Fill) --- */

static int parse_u64_token(const char *tok, uint64_t *out) {
    if (!tok || !tok[0])
        return 0;
    char *end = NULL;
    int base = 10;
    if (tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) {
        base = 16;
        tok += 2;
        if (!tok[0])
            return 0;
    }
    if (!isxdigit((unsigned char)tok[0]))
        return 0;
    errno = 0;
    unsigned long long val = strtoull(tok, &end, base);
    if (errno || !end || *end != '\0')
        return 0;
    *out = (uint64_t)val;
    return 1;
}

static int parse_size_token(const char *tok, size_t *out) {
    uint64_t v = 0;
    if (!parse_u64_token(tok, &v) || (uint64_t)(size_t)v != v)
        return 0;
    *out = (size_t)v;
    return 1;
}

static size_t split_tokens(char *buf, char **tokens, size_t max_tokens) {
    size_t count = 0;
    char *p = buf;
    while (*p && count < max_tokens) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        tokens[count++] = p;
        while (*p && *p != ' ' && *p != '\t')
            p++;
        if (*p)
            *p++ = '\0';
    }
    return count;
}

static int parse_xor_prefix(const char *tok, uint8_t *key, size_t capacity, size_t *key_len) {
    if (strncmp(tok, "xor:", 4) != 0 && strncmp(tok, "XOR:", 4) != 0)
        return -1;
    const char *hex = tok + 4;
    size_t len = strlen(hex);
    if (!len || !editor_parse_hex(hex, len, key, capacity, key_len) || *key_len == 0)
        return 0;
    return 1;
}

static void open_prompt(blockOpsPromptKind kind) {
    global_cfg.block_ops_prompt = (int)kind;
    global_cfg.block_ops_mode = BLOCK_OPS_FILL_HEX;
    global_cfg.block_ops_input_length = 0;
    global_cfg.block_ops_input[0] = '\0';
    global_cfg.edit_nibble = 0;
    global_cfg.statusmsg[0] = '\0';
}

void block_ops_open_put(void) {
    if (!block_has_selection()) {
        editor_set_status_message("No block marked");
        return;
    }
    open_prompt(BLOCK_OPS_PROMPT_PUT);
}

void block_ops_open_get(void) {
    if (!global_cfg.fp || !global_cfg.num_bytes) {
        editor_set_status_message("Open a non-empty regular file first");
        return;
    }
    if (global_cfg.cur_byte >= global_cfg.num_bytes) {
        editor_set_status_message("End of file: overwrite existing bytes only");
        return;
    }
    open_prompt(BLOCK_OPS_PROMPT_GET);
}

/* The cursor stays, as in Hiew, so that Ctrl-U shows what it brings back. */
static void nop_current_instruction(void) {
    size_t start, end;
    char errbuf[128] = {0};
    if (!disassembler_instruction_at(global_cfg.cur_byte, &start, &end)) {
        editor_set_status_message("No instruction at the cursor");
        return;
    }
    size_t length = end - start;
    if (!block_ops_nop_instruction(start, length, errbuf, sizeof(errbuf))) {
        editor_set_status_message("Cannot NOP: %s", errbuf);
        return;
    }
    global_cfg.edit_nibble = 0;
    editor_set_status_message("NOP: %zu byte%s at %zx (F9 save, Ctrl-U undo)",
                              length, length == 1 ? "" : "s", start);
}

void block_ops_open_fill(void) {
    if (global_cfg.mode != HEX_MODE && global_cfg.mode != DISASSEMBLER_MODE) {
        editor_set_status_message("Block fill is available in Hex or Disassembler mode");
        return;
    }
    if (!block_has_selection()) {
        if (global_cfg.mode == DISASSEMBLER_MODE || global_cfg.edit_from_disasm)
            nop_current_instruction();
        else
            editor_set_status_message("No block marked");
        return;
    }
    open_prompt(BLOCK_OPS_PROMPT_FILL);
}

static void prefill_prompt_offset(size_t offset) {
    int n = snprintf(global_cfg.block_ops_input, sizeof(global_cfg.block_ops_input),
                     "0x%zx", offset);
    if (n > 0) {
        global_cfg.block_ops_input_length = (size_t)n < sizeof(global_cfg.block_ops_input)
            ? (size_t)n : sizeof(global_cfg.block_ops_input) - 1;
    }
}

void block_ops_open_print(void) {
    if (!block_has_selection()) {
        editor_set_status_message("No block marked");
        return;
    }
    open_prompt(BLOCK_OPS_PROMPT_PRINT);
    global_cfg.block_ops_mode = global_cfg.mode == DISASSEMBLER_MODE
        ? (int)DISASSEMBLER_MODE : (int)HEX_MODE;
}

void block_ops_open_delete(void) {
    if (!block_has_selection()) {
        editor_set_status_message("No block marked");
        return;
    }
    if (hex_edit_dirty_count() > 0) {
        editor_set_status_message("Unsaved hex edits pending; save (F9) or discard first");
        return;
    }
    open_prompt(BLOCK_OPS_PROMPT_DELETE);
}

void block_ops_open_insert(void) {
    if (!global_cfg.fp || !global_cfg.filename) {
        editor_set_status_message("Open a regular file first");
        return;
    }
    if (hex_edit_dirty_count() > 0) {
        editor_set_status_message("Unsaved hex edits pending; save (F9) or discard first");
        return;
    }
    open_prompt(BLOCK_OPS_PROMPT_INSERT);
}

void block_ops_open_copy(void) {
    if (!block_has_selection()) {
        editor_set_status_message("No block marked");
        return;
    }
    if (hex_edit_dirty_count() > 0) {
        editor_set_status_message("Unsaved hex edits pending; save (F9) or discard first");
        return;
    }
    open_prompt(BLOCK_OPS_PROMPT_COPY);
    global_cfg.block_ops_mode = global_cfg.insert_mode ? 1 : 0;
    prefill_prompt_offset(global_cfg.cur_byte);
}

void block_ops_open_move(void) {
    if (!block_has_selection()) {
        editor_set_status_message("No block marked");
        return;
    }
    if (hex_edit_dirty_count() > 0) {
        editor_set_status_message("Unsaved hex edits pending; save (F9) or discard first");
        return;
    }
    open_prompt(BLOCK_OPS_PROMPT_MOVE);
    global_cfg.block_ops_mode = global_cfg.insert_mode ? 1 : 0;
    prefill_prompt_offset(global_cfg.cur_byte);
}

static void submit_put(void) {
    size_t start = 0, end = 0;
    if (!block_bounds(&start, &end)) {
        editor_set_status_message("No block marked");
        global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
        return;
    }
    char copy[BLOCK_OPS_INPUT_MAX];
    snprintf(copy, sizeof(copy), "%s", global_cfg.block_ops_input);
    char *tokens[4];
    size_t ntok = split_tokens(copy, tokens, 4);
    if (ntok == 0 || ntok > 3) {
        editor_set_status_message("Usage: path [offset|*] [xor:HEX]");
        return;
    }

    const char *path = tokens[0];
    size_t dest_offset = 0;
    int append = 0;
    int have_offset = 0;
    uint8_t xor_key[BLOCK_OPS_INPUT_MAX / 2];
    size_t xor_len = 0;

    for (size_t i = 1; i < ntok; ++i) {
        int xr = parse_xor_prefix(tokens[i], xor_key, sizeof(xor_key), &xor_len);
        if (xr == 0) {
            editor_set_status_message("Invalid xor:HEX key");
            return;
        }
        if (xr == 1)
            continue;
        if (have_offset) {
            editor_set_status_message("Unexpected argument '%s'", tokens[i]);
            return;
        }
        if (strcmp(tokens[i], "*") == 0) {
            append = 1;
        } else if (!parse_size_token(tokens[i], &dest_offset)) {
            editor_set_status_message("Invalid destination offset '%s'", tokens[i]);
            return;
        }
        have_offset = 1;
    }

    size_t len = end - start + 1;
    char errbuf[128] = {0};
    if (!block_ops_put(start, len, path, dest_offset, append,
                       xor_len ? xor_key : NULL, xor_len,
                       errbuf, sizeof(errbuf))) {
        editor_set_status_message("PutBlk failed: %s", errbuf);
        return;
    }
    global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
    editor_set_status_message("PutBlk: wrote %zu byte%s to %s",
                              len, len == 1 ? "" : "s", path);
}

static void submit_get(void) {
    char copy[BLOCK_OPS_INPUT_MAX];
    snprintf(copy, sizeof(copy), "%s", global_cfg.block_ops_input);
    char *tokens[5];
    size_t ntok = split_tokens(copy, tokens, 5);
    if (ntok == 0 || ntok > 4) {
        editor_set_status_message("Usage: path [offset] [length] [xor:HEX]");
        return;
    }

    const char *path = tokens[0];
    size_t src_offset = 0;
    size_t max_len = 0;
    int pos_args = 0;
    uint8_t xor_key[BLOCK_OPS_INPUT_MAX / 2];
    size_t xor_len = 0;

    for (size_t i = 1; i < ntok; ++i) {
        int xr = parse_xor_prefix(tokens[i], xor_key, sizeof(xor_key), &xor_len);
        if (xr == 0) {
            editor_set_status_message("Invalid xor:HEX key");
            return;
        }
        if (xr == 1)
            continue;
        size_t val = 0;
        if (!parse_size_token(tokens[i], &val)) {
            editor_set_status_message("Invalid number '%s'", tokens[i]);
            return;
        }
        if (pos_args == 0) {
            src_offset = val;
        } else if (pos_args == 1) {
            max_len = val;
        } else {
            editor_set_status_message("Too many arguments");
            return;
        }
        pos_args++;
    }

    size_t staged = 0;
    char errbuf[128] = {0};
    if (!block_ops_get(path, src_offset, max_len, global_cfg.cur_byte,
                       xor_len ? xor_key : NULL, xor_len,
                       &staged, errbuf, sizeof(errbuf))) {
        editor_set_status_message("GetBlk failed: %s", errbuf);
        return;
    }
    global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
    editor_set_status_message("GetBlk: staged %zu byte%s at %zx (F9 save)",
                              staged, staged == 1 ? "" : "s", global_cfg.cur_byte);
}

static void submit_fill(void) {
    size_t start = 0, end = 0;
    if (!block_bounds(&start, &end)) {
        editor_set_status_message("No block marked");
        global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
        return;
    }
    size_t len = end - start + 1;
    char errbuf[128] = {0};
    int ok = 0;

    switch ((blockOpsFillMode)global_cfg.block_ops_mode) {
        case BLOCK_OPS_FILL_HEX: {
            uint8_t pat[BLOCK_OPS_INPUT_MAX / 2];
            size_t pat_len = 0;
            if (!global_cfg.block_ops_input_length ||
                !editor_parse_hex(global_cfg.block_ops_input,
                                  global_cfg.block_ops_input_length,
                                  pat, sizeof(pat), &pat_len) ||
                pat_len == 0) {
                editor_set_status_message("Enter complete hex byte pairs");
                return;
            }
            ok = block_ops_fill_pattern(start, len, pat, pat_len, errbuf, sizeof(errbuf));
            break;
        }
        case BLOCK_OPS_FILL_TEXT:
            if (!global_cfg.block_ops_input_length) {
                editor_set_status_message("Enter ASCII text pattern");
                return;
            }
            ok = block_ops_fill_pattern(start, len,
                                        (const uint8_t *)global_cfg.block_ops_input,
                                        global_cfg.block_ops_input_length,
                                        errbuf, sizeof(errbuf));
            break;
        case BLOCK_OPS_FILL_NOP:
            ok = block_ops_fill_nop(start, len, global_cfg.architecture,
                                    global_cfg.big_endian, errbuf, sizeof(errbuf));
            break;
        case BLOCK_OPS_FILL_RANDOM: {
            int seeded = 0;
            uint64_t seed = 0;
            if (global_cfg.block_ops_input_length > 0) {
                if (!parse_u64_token(global_cfg.block_ops_input, &seed)) {
                    editor_set_status_message("Invalid seed; enter hex/dec or leave empty");
                    return;
                }
                seeded = 1;
            }
            ok = block_ops_fill_random(start, len, seeded, seed, errbuf, sizeof(errbuf));
            break;
        }
    }

    if (!ok) {
        editor_set_status_message("Fill failed: %s", errbuf);
        return;
    }
    global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
    editor_set_status_message("Filled %zu byte%s at %zx (F9 save)",
                              len, len == 1 ? "" : "s", start);
}

static char *trim_whitespace(char *s) {
    while (*s == ' ' || *s == '\t')
        s++;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t'))
        s[--len] = '\0';
    return s;
}

static void submit_print(void) {
    size_t start = 0, end = 0;
    if (!block_bounds(&start, &end)) {
        editor_set_status_message("No block marked");
        global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
        return;
    }
    char copy[BLOCK_OPS_INPUT_MAX];
    snprintf(copy, sizeof(copy), "%s", global_cfg.block_ops_input);
    char *path = trim_whitespace(copy);
    if (!path[0]) {
        editor_set_status_message("Enter an output file path, or * for the clipboard");
        return;
    }
    editorMode mode = global_cfg.block_ops_mode == (int)DISASSEMBLER_MODE
        ? DISASSEMBLER_MODE : HEX_MODE;
    if (!(strcmp(path, "*") ? block_ops_export_formatted(start, end, mode, path)
                            : block_ops_copy_formatted(start, end, mode)))
        return;
    global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
}

static void submit_delete(void) {
    size_t start = 0, end = 0;
    if (!block_bounds(&start, &end)) {
        editor_set_status_message("No block marked");
        global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
        return;
    }
    char copy[BLOCK_OPS_INPUT_MAX];
    snprintf(copy, sizeof(copy), "%s", global_cfg.block_ops_input);
    char *answer = trim_whitespace(copy);
    if (strcasecmp(answer, "y") != 0 && strcasecmp(answer, "yes") != 0) {
        editor_set_status_message("Type y or yes and press Enter to confirm deletion");
        return;
    }
    if (!block_ops_delete_range(start, end))
        return;
    global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
}

static void submit_insert(void) {
    char copy[BLOCK_OPS_INPUT_MAX];
    snprintf(copy, sizeof(copy), "%s", global_cfg.block_ops_input);
    char *tok = trim_whitespace(copy);
    size_t count = 0;
    if (!tok[0] || !parse_size_token(tok, &count) || count == 0) {
        editor_set_status_message("Enter a positive byte count (dec or 0xHEX)");
        return;
    }
    if (!block_ops_insert_zeros(global_cfg.cur_byte, count))
        return;
    global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
}

static void submit_copy(void) {
    size_t start = 0, end = 0;
    if (!block_bounds(&start, &end)) {
        editor_set_status_message("No block marked");
        global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
        return;
    }
    char copy[BLOCK_OPS_INPUT_MAX];
    snprintf(copy, sizeof(copy), "%s", global_cfg.block_ops_input);
    char *tok = trim_whitespace(copy);
    size_t dest = 0;
    if (!tok[0] || !parse_size_token(tok, &dest)) {
        editor_set_status_message("Enter destination offset (0xHEX or dec)");
        return;
    }
    if (!block_ops_copy_range(start, end, dest, global_cfg.block_ops_mode != 0))
        return;
    global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
}

static void submit_move(void) {
    size_t start = 0, end = 0;
    if (!block_bounds(&start, &end)) {
        editor_set_status_message("No block marked");
        global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
        return;
    }
    char copy[BLOCK_OPS_INPUT_MAX];
    snprintf(copy, sizeof(copy), "%s", global_cfg.block_ops_input);
    char *tok = trim_whitespace(copy);
    size_t dest = 0;
    if (!tok[0] || !parse_size_token(tok, &dest)) {
        editor_set_status_message("Enter destination offset (0xHEX or dec)");
        return;
    }
    if (!block_ops_move_range(start, end, dest, global_cfg.block_ops_mode != 0))
        return;
    global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
}

void block_ops_keypress(int key) {
    if (key == '\x1b') {
        global_cfg.block_ops_prompt = BLOCK_OPS_PROMPT_NONE;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\t' && global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_FILL) {
        global_cfg.block_ops_mode = (global_cfg.block_ops_mode + 1) % 4;
        global_cfg.block_ops_input_length = 0;
        global_cfg.block_ops_input[0] = '\0';
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\t' && global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_PRINT) {
        global_cfg.block_ops_mode = global_cfg.block_ops_mode == (int)DISASSEMBLER_MODE
            ? (int)HEX_MODE : (int)DISASSEMBLER_MODE;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if ((key == '\t' || key == INS_KEY) &&
        (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_COPY ||
         global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_MOVE)) {
        global_cfg.block_ops_mode = !global_cfg.block_ops_mode;
        global_cfg.statusmsg[0] = '\0';
        return;
    }
    if (key == '\r' || key == '\n') {
        switch ((blockOpsPromptKind)global_cfg.block_ops_prompt) {
            case BLOCK_OPS_PROMPT_PUT:    submit_put();    break;
            case BLOCK_OPS_PROMPT_GET:    submit_get();    break;
            case BLOCK_OPS_PROMPT_FILL:   submit_fill();   break;
            case BLOCK_OPS_PROMPT_PRINT:  submit_print();  break;
            case BLOCK_OPS_PROMPT_DELETE: submit_delete(); break;
            case BLOCK_OPS_PROMPT_INSERT: submit_insert(); break;
            case BLOCK_OPS_PROMPT_COPY:   submit_copy();   break;
            case BLOCK_OPS_PROMPT_MOVE:   submit_move();   break;
            case BLOCK_OPS_PROMPT_NONE:   break;
        }
        return;
    }
    if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_FILL &&
        global_cfg.block_ops_mode == BLOCK_OPS_FILL_NOP)
        return;

    int edited = editor_prompt_key(global_cfg.block_ops_input,
                                   &global_cfg.block_ops_input_length,
                                   sizeof(global_cfg.block_ops_input), key);
    if (edited < 0)
        editor_set_status_message("Input too long; Backspace to correct");
    else if (edited)
        global_cfg.statusmsg[0] = '\0';
}

void block_ops_draw_prompt(append_buffer *ab) {
    char title[128] = "";
    char help[128] = "";
    size_t start = 0, end = 0;

    if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_PUT) {
        snprintf(title, sizeof(title), "PutBlk: path [offset|*] [xor:HEX]");
        if (block_bounds(&start, &end)) {
            snprintf(help, sizeof(help), "Block 0x%zx..0x%zx (%zu bytes) | * appends",
                     start, end, end - start + 1);
        }
    } else if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_GET) {
        snprintf(title, sizeof(title), "GetBlk: path [offset] [length] [xor:HEX]");
        snprintf(help, sizeof(help), "At 0x%zx (up to %zu bytes) | F9 saves",
                 global_cfg.cur_byte,
                 global_cfg.num_bytes > global_cfg.cur_byte
                     ? global_cfg.num_bytes - global_cfg.cur_byte : 0);
    } else if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_FILL) {
        size_t len = block_bounds(&start, &end) ? (end - start + 1) : 0;
        switch ((blockOpsFillMode)global_cfg.block_ops_mode) {
            case BLOCK_OPS_FILL_HEX:
                snprintf(title, sizeof(title), "Fill block [HEX] (0x%zx, %zu bytes)", start, len);
                snprintf(help, sizeof(help), "Hex byte pairs, e.g. 90 or de ad be ef");
                break;
            case BLOCK_OPS_FILL_TEXT:
                snprintf(title, sizeof(title), "Fill block [TEXT] (0x%zx, %zu bytes)", start, len);
                snprintf(help, sizeof(help), "Repeating ASCII pattern");
                break;
            case BLOCK_OPS_FILL_NOP:
                snprintf(title, sizeof(title), "Fill block [NOP: %s] (0x%zx, %zu bytes)",
                         architecture_current_name(), start, len);
                snprintf(help, sizeof(help), "Press Enter to fill with architecture NOPs");
                break;
            case BLOCK_OPS_FILL_RANDOM:
                snprintf(title, sizeof(title), "Fill block [RANDOM] (0x%zx, %zu bytes)",
                         start, len);
                snprintf(help, sizeof(help), "Optional seed (hex/dec), or Enter for urandom");
                break;
        }
    } else if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_PRINT) {
        size_t len = block_bounds(&start, &end) ? (end - start + 1) : 0;
        const char *m = global_cfg.block_ops_mode == (int)DISASSEMBLER_MODE ? "ASM" : "HEX";
        snprintf(title, sizeof(title), "Print block [%s] (0x%zx..0x%zx, %zu bytes)",
                 m, start, end, len);
        snprintf(help, sizeof(help), "Output path, or * for the clipboard | Tab toggles HEX/ASM");
    } else if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_DELETE) {
        size_t len = block_bounds(&start, &end) ? (end - start + 1) : 0;
        snprintf(title, sizeof(title), "Delete block 0x%zx..0x%zx (%zu bytes) and truncate?",
                 start, end, len);
        snprintf(help, sizeof(help), "Type y/yes and Enter to confirm | .backup preserved");
    } else if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_INSERT) {
        snprintf(title, sizeof(title), "Insert NUL bytes at 0x%zx (size %zu)",
                 global_cfg.cur_byte, global_cfg.num_bytes);
        snprintf(help, sizeof(help), "Byte count (decimal or 0xHEX) | .backup preserved");
    } else if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_COPY) {
        size_t len = block_bounds(&start, &end) ? (end - start + 1) : 0;
        snprintf(title, sizeof(title), "Copy block [%s] 0x%zx..0x%zx (%zu bytes) to:",
                 global_cfg.block_ops_mode ? "INSERT" : "OVERWRITE", start, end, len);
        snprintf(help, sizeof(help), "Destination offset (0xHEX or dec) | Tab Overwrite/Insert");
    } else if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_MOVE) {
        size_t len = block_bounds(&start, &end) ? (end - start + 1) : 0;
        snprintf(title, sizeof(title), "Move block [%s] 0x%zx..0x%zx (%zu bytes) to:",
                 global_cfg.block_ops_mode ? "INSERT" : "OVERWRITE", start, end, len);
        snprintf(help, sizeof(help), "Destination offset (0xHEX or dec) | Tab Overwrite/Insert");
    }

    editor_draw_prompt(ab, title, global_cfg.block_ops_input,
                       global_cfg.block_ops_input_length, help);
}

const char *block_ops_prompt_message(void) {
    switch ((blockOpsPromptKind)global_cfg.block_ops_prompt) {
        case BLOCK_OPS_PROMPT_FILL:
            return global_cfg.screencols < 48 ? "Tab mode | Enter fill | Esc cancel"
                : "Tab HEX/TEXT/NOP/RANDOM | Enter fill | Ctrl-U clear | Esc cancel";
        case BLOCK_OPS_PROMPT_PRINT:
            return global_cfg.screencols < 48 ? "Tab HEX/ASM | Enter print | Esc cancel"
                : "Tab HEX/ASM | Enter export | Ctrl-U clear | Esc cancel";
        case BLOCK_OPS_PROMPT_DELETE:
            return global_cfg.screencols < 40 ? "y + Enter delete | Esc cancel"
                : "Type y + Enter to delete & truncate | Esc cancel";
        case BLOCK_OPS_PROMPT_INSERT:
            return global_cfg.screencols < 40 ? "Enter insert | Esc cancel"
                : "Enter insert NUL bytes | Ctrl-U clear | Esc cancel";
        case BLOCK_OPS_PROMPT_COPY:
            return global_cfg.screencols < 48 ? "Tab Ovr/Ins | Enter copy | Esc cancel"
                : "Tab Overwrite/Insert | Enter copy | Ctrl-U clear | Esc cancel";
        case BLOCK_OPS_PROMPT_MOVE:
            return global_cfg.screencols < 48 ? "Tab Ovr/Ins | Enter move | Esc cancel"
                : "Tab Overwrite/Insert | Enter move | Ctrl-U clear | Esc cancel";
        case BLOCK_OPS_PROMPT_PUT:
        case BLOCK_OPS_PROMPT_GET:
        case BLOCK_OPS_PROMPT_NONE:
            break;
    }
    return global_cfg.screencols < 40 ? "Enter apply | Esc cancel"
        : "Enter apply | Ctrl-U clear | Esc cancel";
}
