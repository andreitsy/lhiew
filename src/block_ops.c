#include "lhiew/types.h"
#include "lhiew/block_ops.h"
#include "byte_reader.h"
#include "lhiew/architecture.h"
#include "lhiew/block.h"
#include "lhiew/crypt.h"
#include "lhiew/file_buffer.h"
#include "lhiew/hex_edit.h"
#include "lhiew/input.h"
#include "lhiew/render.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BLOCK_OPS_CHUNK_SIZE 16384u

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

    if (urandom_fd >= 0)
        close(urandom_fd);
    free(buf);
    return ok;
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

void block_ops_open_fill(void) {
    if (global_cfg.mode != HEX_MODE && global_cfg.mode != DISASSEMBLER_MODE) {
        editor_set_status_message("Block fill is available in Hex or Disassembler mode");
        return;
    }
    if (!block_has_selection()) {
        editor_set_status_message("No block marked");
        return;
    }
    open_prompt(BLOCK_OPS_PROMPT_FILL);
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
    if (key == '\r' || key == '\n') {
        if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_PUT)
            submit_put();
        else if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_GET)
            submit_get();
        else if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_FILL)
            submit_fill();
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
    }

    editor_draw_prompt(ab, title, global_cfg.block_ops_input,
                       global_cfg.block_ops_input_length, help);
}

const char *block_ops_prompt_message(void) {
    if (global_cfg.block_ops_prompt == BLOCK_OPS_PROMPT_FILL) {
        return global_cfg.screencols < 48 ? "Tab mode | Enter fill | Esc cancel"
            : "Tab HEX/TEXT/NOP/RANDOM | Enter fill | Ctrl-U clear | Esc cancel";
    }
    return global_cfg.screencols < 40 ? "Enter apply | Esc cancel"
        : "Enter apply | Ctrl-U clear | Esc cancel";
}
