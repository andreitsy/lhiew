#include "lhiew/types.h"
#include "lhiew/analysis.h"
#include "lhiew/addressing.h"
#include "lhiew/architecture.h"
#include "lhiew/binary.h"
#include "lhiew/disassembler.h"
#include "lhiew/editor.h"
#include "lhiew/executable.h"
#include "lhiew/file_buffer.h"
#include "lhiew/input.h"
#include "lhiew/names.h"
#include "lhiew/render.h"
#include "lhiew/terminal.h"
#include "lhiew/wildcard.h"
#include "byte_reader.h"

#include <ctype.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PTR_SCAN_CHUNK          16384
#define PROGRESS_POLL_MASK      0xFFu
#define PROGRESS_INTERVAL_MS    50
#define OFFTBL_STRING_SAMPLE    64
#define OFFTBL_STRING_MAX_SHOW  48

static xrefList refer_list;
static uint64_t refer_target_addr;
static size_t   refer_target_offset;
static size_t   refer_next_index;
static int      atexit_registered;
static int      byte_step;

static void register_cleanup(void) {
    if (!atexit_registered) {
        atexit(analysis_reset_file_state);
        atexit_registered = 1;
    }
}

static int container_is_active(const binaryInfo **out_info) {
    const binaryInfo *info = architecture_binary_info();
    int active = info &&
        (info->status == BINARY_DETECTED ||
         (info->status == BINARY_UNSUPPORTED && global_cfg.architecture_manual)) &&
        info->format != BINARY_FORMAT_RAW;
    if (out_info)
        *out_info = active ? info : NULL;
    return active;
}

static int container_is_64(const binaryInfo *info) {
    if (!info)
        return 0;
    if (info->container_64)
        return 1;
    if (info->format == BINARY_FORMAT_TE) {
        return info->architecture.id == ARCH_AARCH64 ||
               info->architecture.id == ARCH_RISCV64 ||
               (info->architecture.id == ARCH_X86 &&
                info->architecture.x86_mode == MODE_LONG_COMPAT_64);
    }
    return 0;
}

/* Pointer width and byte order per Hiew 8.74: container metadata when detected,
   32-bit little-endian fallback on raw files. */
static void pointer_spec(size_t *width, int *big_endian) {
    const binaryInfo *info = NULL;
    if (container_is_active(&info)) {
        *width = container_is_64(info) ? 8 : 4;
        *big_endian = info->container_big_endian != 0;
    } else {
        *width = 4;
        *big_endian = 0;
    }
}

void analysis_record_break(size_t offset) {
    global_cfg.last_break_offset = offset;
    global_cfg.has_last_break = 1;
}

int analysis_goto_last_break(void) {
    if (!global_cfg.has_last_break) {
        editor_set_status_message("No last break address");
        return 0;
    }
    size_t target = global_cfg.last_break_offset;
    if (target > global_cfg.num_bytes)
        target = global_cfg.num_bytes;
    if (target != global_cfg.cur_byte)
        addressing_jump_push(global_cfg.cur_byte);
    global_cfg.disasm_sync_active = 0;
    global_cfg.cur_byte = target;
    switch_mode();
    editor_set_status_message("Last break at %zx", target);
    return 1;
}

static long elapsed_ms(const struct timespec *from, const struct timespec *to) {
    time_t ds = to->tv_sec - from->tv_sec;
    long dns = to->tv_nsec - from->tv_nsec;
    if (ds > 1000000)
        return 1000000000L;
    return (long)ds * 1000L + dns / 1000000L;
}

int analysis_interactive_progress(size_t current_offset, size_t total, void *ctx) {
    analysisProgressState *state = ctx;
    /* Commands print their results only; they neither draw nor read keys. */
    if (!state || !terminal_is_raw())
        return 1;
    state->last_offset = current_offset;
    if ((state->ticks++ & PROGRESS_POLL_MASK) != 0)
        return 1;

    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return 1;
    if (!state->started) {
        state->start_time = now;
        state->last_draw = now;
        state->started = 1;
        return 1;
    }
    if (elapsed_ms(&state->last_draw, &now) < PROGRESS_INTERVAL_MS)
        return 1;
    state->last_draw = now;

    if (terminal_poll_interrupt(0) > 0) {
        state->aborted = 1;
        analysis_record_break(current_offset);
        return 0;
    }

    if (!global_cfg.window_too_small && global_cfg.terminal_rows >= SCREENROWS_MIN) {
        unsigned pct = total ? (unsigned)((uint64_t)current_offset * 100u / (uint64_t)total) : 0u;
        if (pct > 100u)
            pct = 100u;
        editor_set_status_message("%s: %u%% (%zx) | Esc to abort",
                                  state->label ? state->label : "Scanning",
                                  pct, current_offset);
        editor_refresh_screen();
    }
    return 1;
}

void analysis_reset_file_state(void) {
    analysis_xref_list_free(&refer_list);
    refer_target_addr = 0;
    refer_target_offset = 0;
    refer_next_index = 0;
    byte_step = 0;
    global_cfg.refer_browser = 0;
    global_cfg.refer_choice = 0;
    global_cfg.has_last_break = 0;
    global_cfg.last_break_offset = 0;
    global_cfg.search_disasm = 0;
}

int analysis_get_byte_step(void) {
    return byte_step;
}

void analysis_set_byte_step(int enabled) {
    byte_step = enabled != 0;
}

void analysis_toggle_byte_step(void) {
    byte_step = !byte_step;
    editor_set_status_message(byte_step
                              ? "Search step: 1 byte (data step)"
                              : "Search step: 1 instruction");
}

/* --- 1. Go to pointer under cursor (GoCurs) --- */

int analysis_go_cursor(void) {
    size_t width = 4;
    int be = 0;
    pointer_spec(&width, &be);

    if (!global_cfg.fp || !global_cfg.num_bytes ||
        !byte_span(global_cfg.num_bytes, global_cfg.cur_byte, width)) {
        editor_set_status_message("Not enough bytes for %zu-bit pointer at %zx",
                                  width * 8, global_cfg.cur_byte);
        return 0;
    }

    uint8_t raw[8];
    if (!file_read(global_cfg.cur_byte, raw, width)) {
        file_report_error();
        return 0;
    }
    uint64_t ptr = width == 8 ? read_u64(raw, be) : (uint64_t)read_u32(raw, be);

    size_t target = 0;
    int mapped = 0;
    const binaryInfo *info = NULL;
    int container = container_is_active(&info);

    if (!(container && ptr == 0) && addressing_local_to_offset(ptr, &target) &&
        target < global_cfg.num_bytes) {
        mapped = 1;
    } else if (ptr < (uint64_t)global_cfg.num_bytes) {
        target = (size_t)ptr;
        mapped = 1;
    }

    if (!mapped) {
        editor_set_status_message("Pointer 0x%" PRIx64 " is out of range", ptr);
        return 0;
    }

    addressing_jump_push(global_cfg.cur_byte);
    global_cfg.disasm_sync_active = 0;
    global_cfg.cur_byte = target;
    switch_mode();
    editor_set_status_message("GoCurs: 0x%" PRIx64 " -> %zx (BkSp returns)", ptr, target);
    return 1;
}

/* --- Region collection & deduplication --- */

typedef struct regionVec {
    binaryRegion *items;
    size_t        count;
    size_t        capacity;
    int           exec_only;
    int           oom;
} regionVec;

static int region_vec_visit(const binaryRegion *region, void *ctx) {
    regionVec *vec = ctx;
    if (vec->exec_only && !region->executable)
        return 1;
    if (!region->size)
        return 1;
    if (vec->count == vec->capacity) {
        size_t next_cap = vec->capacity ? vec->capacity * 2 : 16;
        if (next_cap < vec->capacity || next_cap > SIZE_MAX / sizeof(*vec->items)) {
            vec->oom = 1;
            return 0;
        }
        binaryRegion *grown = realloc(vec->items, next_cap * sizeof(*grown));
        if (!grown) {
            vec->oom = 1;
            return 0;
        }
        vec->items = grown;
        vec->capacity = next_cap;
    }
    vec->items[vec->count++] = *region;
    return 1;
}

static int compare_regions(const void *a, const void *b) {
    const binaryRegion *ra = a;
    const binaryRegion *rb = b;
    if (ra->offset < rb->offset) return -1;
    if (ra->offset > rb->offset) return 1;
    if (ra->size > rb->size) return -1;
    if (ra->size < rb->size) return 1;
    return 0;
}

static int collect_scan_regions(int exec_only, binaryRegion **out_regions, size_t *out_count) {
    *out_regions = NULL;
    *out_count = 0;
    if (!global_cfg.num_bytes)
        return 1;

    const binaryInfo *info = NULL;
    int container = container_is_active(&info);
    regionVec vec = {.exec_only = exec_only};

    if (container) {
        architecture_enum_regions(region_vec_visit, &vec);
        if (vec.oom) {
            free(vec.items);
            return 0;
        }
        if (!vec.count) {
            free(vec.items);
            return 1;
        }
    } else {
        binaryRegion whole = {0, global_cfg.num_bytes, 0, 1};
        if (!region_vec_visit(&whole, &vec)) {
            free(vec.items);
            return 0;
        }
    }

    if (vec.count > 1)
        qsort(vec.items, vec.count, sizeof(*vec.items), compare_regions);

    /* Clip overlapping regions so every byte is visited at most once. */
    size_t write_idx = 0;
    size_t covered_end = 0;
    for (size_t i = 0; i < vec.count; ++i) {
        binaryRegion r = vec.items[i];
        size_t r_end = r.offset + r.size;
        if (r_end <= covered_end)
            continue;
        if (r.offset < covered_end) {
            size_t delta = covered_end - r.offset;
            r.offset += delta;
            r.address += delta;
            r.size -= delta;
        }
        covered_end = r.offset + r.size;
        vec.items[write_idx++] = r;
    }

    *out_regions = vec.items;
    *out_count = write_idx;
    return 1;
}

/* --- 2. Cross-references (Refer) --- */

const char *analysis_xref_kind_name(xrefKind kind) {
    switch (kind) {
        case XREF_CALL: return "CALL";
        case XREF_JMP:  return "JMP";
        case XREF_PTR:  return "PTR";
        default:        return "REF";
    }
}

void analysis_xref_list_free(xrefList *list) {
    if (!list)
        return;
    free(list->items);
    *list = (xrefList){0};
}

static void copy_text(char *dst, size_t dst_size, const char *src) {
    if (!dst || !dst_size)
        return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strnlen(src, dst_size - 1);
    if (len)
        memcpy(dst, src, len);
    dst[len] = '\0';
}

static int xref_list_append(xrefList *list, size_t offset, uint64_t address,
                            xrefKind kind, const char *context) {
    if (list->count == list->capacity) {
        size_t next_cap = list->capacity ? list->capacity * 2 : 32;
        if (next_cap < list->capacity || next_cap > SIZE_MAX / sizeof(*list->items))
            return 0;
        xrefEntry *grown = realloc(list->items, next_cap * sizeof(*grown));
        if (!grown)
            return 0;
        list->items = grown;
        list->capacity = next_cap;
    }
    xrefEntry *entry = &list->items[list->count++];
    entry->offset = offset;
    entry->address = address;
    entry->kind = kind;
    copy_text(entry->context, sizeof(entry->context), context);
    return 1;
}

typedef struct byteSpanRec {
    size_t start;
    size_t end;
} byteSpanRec;

typedef struct spanVec {
    byteSpanRec *items;
    size_t       count;
    size_t       capacity;
} spanVec;

static int span_vec_append(spanVec *vec, size_t start, size_t end) {
    if (vec->count == vec->capacity) {
        size_t next_cap = vec->capacity ? vec->capacity * 2 : 32;
        if (next_cap < vec->capacity || next_cap > SIZE_MAX / sizeof(*vec->items))
            return 0;
        byteSpanRec *grown = realloc(vec->items, next_cap * sizeof(*grown));
        if (!grown)
            return 0;
        vec->items = grown;
        vec->capacity = next_cap;
    }
    vec->items[vec->count++] = (byteSpanRec){start, end};
    return 1;
}

static int span_vec_contains(const spanVec *vec, size_t offset) {
    for (size_t i = 0; i < vec->count; ++i) {
        if (offset >= vec->items[i].start && offset < vec->items[i].end)
            return 1;
    }
    return 0;
}

typedef struct xrefScanCtx {
    uint64_t           target_addr;
    size_t             target_offset;
    int                has_target_offset;
    size_t             region_end;
    size_t             total_bytes;
    size_t             max_results;
    xrefList          *out;
    spanVec           *spans;
    analysisProgressFn progress;
    void              *progress_ctx;
    int                oom;
} xrefScanCtx;

static int xref_check_row(const disassemblerRow *row, xrefScanCtx *s) {
    int matched = 0;
    xrefKind kind = XREF_JMP;

    if (row->has_branch_target) {
        if (s->has_target_offset ? row->branch_target == s->target_offset
                                 : row->branch_target_addr == s->target_addr) {
            matched = 1;
            kind = row->branch_is_call ? XREF_CALL : XREF_JMP;
        }
    } else if (!s->has_target_offset && s->target_addr != 0 &&
               row->branch_target_addr == s->target_addr) {
        matched = 1;
        kind = row->branch_is_call ? XREF_CALL : XREF_JMP;
    }

    if (!matched && row->has_mem_target) {
        if (s->has_target_offset && row->mem_target_offset != SIZE_MAX
                ? row->mem_target_offset == s->target_offset
                : !architecture_is_object_file() && row->mem_target_addr == s->target_addr) {
            matched = 1;
            kind = row->mem_is_call ? XREF_CALL
                 : (row->mem_is_jump ? XREF_JMP : XREF_PTR);
        }
    }

    if (matched) {
        if (!xref_list_append(s->out, row->start_byte, row->address, kind, row->diss_str) ||
            !span_vec_append(s->spans, row->start_byte, row->end_byte)) {
            s->oom = 1;
            return 0;
        }
        if (s->max_results && s->out->count >= s->max_results) {
            s->out->truncated = 1;
            return 0;
        }
    }

    return 1;
}

static int xref_visit_row(const disassemblerRow *row, void *ctx) {
    xrefScanCtx *s = ctx;
    if (row->start_byte >= s->region_end)
        return 0;
    if (s->progress && !s->progress(row->start_byte, s->total_bytes, s->progress_ctx)) {
        s->out->aborted = 1;
        s->out->break_offset = row->start_byte;
        analysis_record_break(row->start_byte);
        return 0;
    }

    if (!xref_check_row(row, s))
        return 0;

    if (row->end_byte >= s->region_end)
        return 0;
    return 1;
}

static int xref_one_insn_visit(const disassemblerRow *row, void *ctx) {
    xrefScanCtx *s = ctx;
    if (row->start_byte < s->region_end && row->end_byte <= s->region_end)
        (void)xref_check_row(row, s);
    return 0;
}

static void encode_ptr(uint64_t value, size_t width, int be, uint8_t out[8]) {
    if (be) {
        for (size_t i = 0; i < width; ++i)
            out[width - 1 - i] = (uint8_t)(value >> (8 * i));
    } else {
        for (size_t i = 0; i < width; ++i)
            out[i] = (uint8_t)(value >> (8 * i));
    }
}

static int compare_xrefs(const void *a, const void *b) {
    const xrefEntry *xa = a;
    const xrefEntry *xb = b;
    if (xa->offset < xb->offset) return -1;
    if (xa->offset > xb->offset) return 1;
    if (xa->kind < xb->kind) return -1;
    if (xa->kind > xb->kind) return 1;
    return 0;
}

int analysis_find_xrefs(uint64_t target_addr, size_t target_offset,
                        xrefList *out, size_t max_results,
                        analysisProgressFn progress, void *ctx) {
    if (!out)
        return 0;
    *out = (xrefList){0};
    if (!global_cfg.fp || !global_cfg.num_bytes)
        return 1;

    int has_target_offset = target_offset < global_cfg.num_bytes;
    uint64_t effective_addr = target_addr;
    if (effective_addr == 0 && has_target_offset && target_offset != 0)
        (void)addressing_offset_to_local(target_offset, &effective_addr);

    binaryRegion *exec_regions = NULL;
    size_t exec_count = 0;
    binaryRegion *all_regions = NULL;
    size_t all_count = 0;

    if (!collect_scan_regions(1, &exec_regions, &exec_count) ||
        !collect_scan_regions(0, &all_regions, &all_count)) {
        free(exec_regions);
        free(all_regions);
        return 0;
    }

    spanVec spans = {0};
    int ok = 1;

    /* Pass 1: Disassemble executable regions for direct calls/jumps & RIP-relative refs. */
    if (global_cfg.architecture != ARCH_UNKNOWN && exec_count > 0) {
        int saved_nops = global_cfg.pack_nops;
        int saved_int3 = global_cfg.pack_int3;
        global_cfg.pack_nops = 0;
        global_cfg.pack_int3 = 0;

        xrefScanCtx sctx = {
            .target_addr = effective_addr,
            .target_offset = target_offset,
            .has_target_offset = has_target_offset,
            .total_bytes = global_cfg.num_bytes,
            .max_results = max_results,
            .out = out,
            .spans = &spans,
            .progress = progress,
            .progress_ctx = ctx,
        };

        for (size_t i = 0; i < exec_count; ++i) {
            size_t r_start = exec_regions[i].offset;
            size_t r_end = r_start + exec_regions[i].size;
            sctx.region_end = r_end;
            if (byte_step) {
                for (size_t pos = r_start; pos < r_end; ++pos) {
                    if (progress && !progress(pos, global_cfg.num_bytes, ctx)) {
                        out->aborted = 1;
                        out->break_offset = pos;
                        analysis_record_break(pos);
                        break;
                    }
                    disassemble_scan(pos, xref_one_insn_visit, &sctx);
                    if (sctx.oom || out->aborted || out->truncated)
                        break;
                }
            } else {
                disassemble_scan(r_start, xref_visit_row, &sctx);
            }
            if (sctx.oom) {
                ok = 0;
                break;
            }
            if (out->aborted || out->truncated)
                break;
        }

        global_cfg.pack_nops = saved_nops;
        global_cfg.pack_int3 = saved_int3;
    }

    /* Pass 2: Scan mapped regions (or whole raw file) for pointer-sized values. */
    if (ok && !out->aborted && !out->truncated && all_count > 0) {
        const binaryInfo *info = NULL;
        size_t ptr_size = 4;
        int be = 0;
        if (container_is_active(&info)) {
            ptr_size = container_is_64(info) ? 8 : 4;
            be = info->container_big_endian != 0;
        } else {
            ptr_size = effective_addr > UINT32_MAX ? 8 : 4;
            be = global_cfg.big_endian != 0;
        }

        /* A zero is no pointer, not even in a file whose first address is zero. 64-bit ELF
           object files have zeros for all their pointers: the relocations hold the addresses. */
        uint64_t stored = addressing_local_to_stored(effective_addr);
        int has_pointers = stored && !(ptr_size == 8 && architecture_is_object_file());
        if (has_pointers && (ptr_size == 8 || stored <= UINT32_MAX)) {
            uint8_t needle[8] = {0};
            encode_ptr(stored, ptr_size, be, needle);
            uint8_t *buf = malloc(PTR_SCAN_CHUNK);
            if (!buf) {
                ok = 0;
            } else {
                for (size_t r = 0; r < all_count && ok && !out->aborted && !out->truncated; ++r) {
                    size_t pos = all_regions[r].offset;
                    size_t end = all_regions[r].offset + all_regions[r].size;
                    if (end - pos < ptr_size)
                        continue;
                    while (pos < end && end - pos >= ptr_size) {
                        if (progress && !progress(pos, global_cfg.num_bytes, ctx)) {
                            out->aborted = 1;
                            out->break_offset = pos;
                            analysis_record_break(pos);
                            break;
                        }
                        size_t remain = end - pos;
                        size_t chunk = remain < PTR_SCAN_CHUNK ? remain : PTR_SCAN_CHUNK;
                        if (!file_read(pos, buf, chunk))
                            break;
                        size_t limit = chunk - ptr_size;
                        for (size_t j = 0; j <= limit; ++j) {
                            if (buf[j] != needle[0] ||
                                memcmp(buf + j, needle, ptr_size) != 0)
                                continue;
                            size_t hit_off = pos + j;
                            if (span_vec_contains(&spans, hit_off))
                                continue;
                            uint64_t hit_addr = (uint64_t)hit_off;
                            (void)addressing_offset_to_local(hit_off, &hit_addr);
                            const char *sym = names_get_symbol(hit_off);
                            char desc[DISASSEMBLED_BUFFER_SIZE];
                            if (ptr_size == 8) {
                                if (sym)
                                    snprintf(desc, sizeof(desc), "ptr64 0x%016" PRIx64 " (%.80s)",
                                             stored, sym);
                                else
                                    snprintf(desc, sizeof(desc), "ptr64 0x%016" PRIx64,
                                             stored);
                            } else {
                                if (sym)
                                    snprintf(desc, sizeof(desc), "ptr32 0x%08" PRIx64 " (%.80s)",
                                             stored, sym);
                                else
                                    snprintf(desc, sizeof(desc), "ptr32 0x%08" PRIx64,
                                             stored);
                            }
                            if (!xref_list_append(out, hit_off, hit_addr, XREF_PTR, desc)) {
                                ok = 0;
                                break;
                            }
                            if (max_results && out->count >= max_results) {
                                out->truncated = 1;
                                break;
                            }
                        }
                        if (!ok || out->truncated || pos + chunk >= end)
                            break;
                        pos += chunk - (ptr_size - 1);
                    }
                }
                free(buf);
            }
        }
    }

    free(spans.items);
    free(exec_regions);
    free(all_regions);

    if (!ok) {
        analysis_xref_list_free(out);
        return 0;
    }
    if (out->count > 1)
        qsort(out->items, out->count, sizeof(*out->items), compare_xrefs);
    return 1;
}

/* --- 3. Pointer Table View (OffTbl) --- */

const char *analysis_offtbl_kind_name(offTblKind kind) {
    switch (kind) {
        case OFFTBL_UNMAPPED: return "unmapped";
        case OFFTBL_MAPPED:   return "mapped";
        case OFFTBL_NAME:     return "name";
        case OFFTBL_IMPORT:   return "import";
        case OFFTBL_HEADER:   return "header";
        case OFFTBL_STRING:   return "string";
        case OFFTBL_REGION:   return "region";
        default:              return "unknown";
    }
}

void analysis_offtbl_list_free(offTblList *list) {
    if (!list)
        return;
    free(list->items);
    *list = (offTblList){0};
}

static int is_ascii_printable(uint8_t byte) {
    return byte >= 0x20 && byte <= 0x7e;
}

static int probe_string_preview(size_t offset, char *out, size_t out_size) {
    if (!out || out_size < 4 || offset >= global_cfg.num_bytes)
        return 0;
    uint8_t sample[OFFTBL_STRING_SAMPLE];
    size_t avail = global_cfg.num_bytes - offset;
    size_t to_read = avail < sizeof(sample) ? avail : sizeof(sample);
    if (to_read < 2 || !file_read(offset, sample, to_read))
        return 0;

    /* Check ASCII string first. */
    size_t ascii_len = 0;
    while (ascii_len < to_read && is_ascii_printable(sample[ascii_len]))
        ascii_len++;
    if (ascii_len >= 4 || (ascii_len >= 2 && ascii_len < to_read && sample[ascii_len] == 0)) {
        size_t show = ascii_len < OFFTBL_STRING_MAX_SHOW ? ascii_len : OFFTBL_STRING_MAX_SHOW;
        int truncated = ascii_len > show || (ascii_len == to_read && offset + to_read < global_cfg.num_bytes);
        snprintf(out, out_size, "\"%.*s%s\"", (int)show, (const char *)sample,
                 truncated ? "..." : "");
        return 1;
    }

    /* Check UTF-16LE string preview. */
    char wide[OFFTBL_STRING_SAMPLE / 2 + 1];
    size_t wlen = 0;
    while (2 * wlen + 1 < to_read &&
           is_ascii_printable(sample[2 * wlen]) && sample[2 * wlen + 1] == 0) {
        wide[wlen] = (char)sample[2 * wlen];
        wlen++;
    }
    int wide_nul = (2 * wlen + 1 < to_read &&
                    sample[2 * wlen] == 0 && sample[2 * wlen + 1] == 0);
    if (wlen >= 4 || (wlen >= 2 && wide_nul)) {
        wide[wlen] = '\0';
        snprintf(out, out_size, "L\"%s\"", wide);
        return 1;
    }
    return 0;
}

static void resolve_offtbl_target(size_t target_offset, const executableInfo *exe,
                                  offTblEntry *entry) {
    const char *sym = names_get_symbol(target_offset);
    if (sym) {
        entry->kind = OFFTBL_NAME;
        copy_text(entry->label, sizeof(entry->label), sym);
        return;
    }

    if (exe && exe->count > 0) {
        const executableRow *exact_import = NULL;
        const executableRow *exact_header = NULL;
        for (size_t i = 0; i < exe->count; ++i) {
            const executableRow *row = &exe->rows[i];
            int exact = (row->offset == target_offset) ||
                        (row->mirror_offset != SIZE_MAX && row->mirror_offset == target_offset);
            if (!exact)
                continue;
            if ((row->kind == EXE_IMPORT || row->kind == EXE_MODULE) && !exact_import)
                exact_import = row;
            else if (!exact_header)
                exact_header = row;
        }
        if (exact_import) {
            entry->kind = OFFTBL_IMPORT;
            copy_text(entry->label, sizeof(entry->label), exact_import->label);
            return;
        }
        if (exact_header) {
            entry->kind = OFFTBL_HEADER;
            copy_text(entry->label, sizeof(entry->label), exact_header->label);
            return;
        }
    }

    if (probe_string_preview(target_offset, entry->label, sizeof(entry->label))) {
        entry->kind = OFFTBL_STRING;
        return;
    }

    if (exe && exe->count > 0) {
        for (size_t i = 0; i < exe->count; ++i) {
            const executableRow *row = &exe->rows[i];
            if (row->kind == EXE_REGION && row->length > 0 &&
                target_offset >= row->offset &&
                target_offset - row->offset < row->length) {
                entry->kind = OFFTBL_REGION;
                copy_text(entry->label, sizeof(entry->label), row->label);
                return;
            }
        }
    }

    const char *cmt = names_get_comment(target_offset);
    entry->kind = OFFTBL_MAPPED;
    if (cmt)
        snprintf(entry->label, sizeof(entry->label), "; %.120s", cmt);
    else
        entry->label[0] = '\0';
}

int analysis_inspect_offtbl(size_t start, size_t count, offTblList *out) {
    if (!out)
        return 0;
    *out = (offTblList){0};

    size_t ptr_size = 4;
    int be = 0;
    pointer_spec(&ptr_size, &be);
    out->pointer_size = ptr_size;

    if (!global_cfg.fp || !global_cfg.num_bytes || start >= global_cfg.num_bytes || !count)
        return 1;

    const binaryInfo *info = NULL;
    int container = container_is_active(&info);
    byteSource src = file_source();
    executableInfo exe = {0};
    if (container) {
        if (global_cfg.macho_slice_selected)
            executable_parse_slice(&src, global_cfg.macho_slice, &exe);
        else
            executable_parse(&src, &exe);
    }

    int ok = 1;
    for (size_t i = 0; i < count; ++i) {
        if (i > (global_cfg.num_bytes - start) / ptr_size)
            break;
        size_t slot_offset = start + i * ptr_size;
        if (!byte_span(global_cfg.num_bytes, slot_offset, ptr_size))
            break;

        uint8_t raw[8];
        if (!file_read(slot_offset, raw, ptr_size))
            break;
        uint64_t value = ptr_size == 8 ? read_u64(raw, be) : (uint64_t)read_u32(raw, be);

        size_t target_offset = 0;
        int mapped = 0;
        if (container) {
            if (value != 0) {
                if (binary_address_to_offset(&src, info, value, &target_offset) &&
                    target_offset < global_cfg.num_bytes) {
                    mapped = 1;
                } else if ((info->format == BINARY_FORMAT_PE ||
                            info->format == BINARY_FORMAT_TE) &&
                           info->image_base && value < info->image_base &&
                           value <= UINT64_MAX - info->image_base &&
                           binary_address_to_offset(&src, info, info->image_base + value,
                                                    &target_offset) &&
                           target_offset < global_cfg.num_bytes) {
                    mapped = 1;
                }
            }
        } else {
            if (addressing_local_to_offset(value, &target_offset) &&
                target_offset < global_cfg.num_bytes)
                mapped = 1;
        }

        if (out->count == out->capacity) {
            size_t next_cap = out->capacity ? out->capacity * 2 : 16;
            if (next_cap < out->capacity || next_cap > SIZE_MAX / sizeof(*out->items)) {
                ok = 0;
                break;
            }
            offTblEntry *grown = realloc(out->items, next_cap * sizeof(*grown));
            if (!grown) {
                ok = 0;
                break;
            }
            out->items = grown;
            out->capacity = next_cap;
        }

        offTblEntry *entry = &out->items[out->count++];
        *entry = (offTblEntry){
            .slot_offset = slot_offset,
            .value = value,
            .pointer_size = ptr_size,
            .mapped = mapped,
            .target_offset = mapped ? target_offset : 0,
            .kind = OFFTBL_UNMAPPED,
        };
        if (mapped)
            resolve_offtbl_target(target_offset, &exe, entry);
    }

    executable_free(&exe);
    if (!ok) {
        analysis_offtbl_list_free(out);
        return 0;
    }
    return 1;
}

/* --- 4. Disassembler Multi-Instruction Wildcard Sequence Search --- */

static int is_ascii_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

size_t analysis_strip_comment(const char *text, char *out, size_t out_size) {
    if (!out || !out_size)
        return 0;
    if (!text) {
        out[0] = '\0';
        return 0;
    }
    const char *semi = strchr(text, ';');
    size_t len = semi ? (size_t)(semi - text) : strlen(text);
    const char *start = text;
    while (len && is_ascii_space((unsigned char)*start)) {
        start++;
        len--;
    }
    while (len && is_ascii_space((unsigned char)start[len - 1]))
        len--;
    if (len >= out_size)
        len = out_size - 1;
    if (len)
        memcpy(out, start, len);
    out[len] = '\0';
    return len;
}

static int is_word_char(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '_';
}

static int is_hex_digit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

/* Decimal digits followed by t, as in 10t. */
static int parse_decimal(const char *text, size_t length, uint64_t *value) {
    *value = 0;
    if (length < 2 || text[length - 1] != 't')
        return 0;
    for (size_t i = 0; i + 1 < length; ++i) {
        unsigned digit = (unsigned)(text[i] - '0');
        if (digit > 9 || *value > (UINT64_MAX - digit) / 10)
            return 0;
        *value = *value * 10 + digit;
    }
    return 1;
}

/* Bytes that rewriting a text of this length can take, with the terminator. */
#define CANONICAL_SIZE(length) (3 * (length) + 1)

/* Rewrite the text or the pattern of an instruction so that spacing and the spelling of
   numbers make no difference: lower case, no spaces beside punctuation, and x86 numbers,
   which are hexadecimal with or without 0x, as 0x and digits without leading zeros. */
static size_t canonical_instruction(const char *text, size_t length, int is_pattern, char *out) {
    static const char open[] = "[(,+-:", close[] = "]),+-:";
    int numbers = global_cfg.architecture == ARCH_X86;
    size_t size = 0;
    for (size_t i = 0; i < length;) {
        char last = size ? out[size - 1] : ' ';
        char c = (char)tolower((unsigned char)text[i]);
        if (is_ascii_space((unsigned char)c)) {
            while (i < length && is_ascii_space((unsigned char)text[i]))
                i++;
            if (i < length && !strchr(close, text[i]) && !strchr(open, last) && last != ' ')
                out[size++] = ' ';
            continue;
        }
        if (is_pattern && c == '{') {                   /* A set is not a number. */
            const char *end = memchr(text + i, '}', length - i);
            size_t set = end ? (size_t)(end - (text + i)) + 1 : 1;
            memcpy(out + size, text + i, set);
            size += set;
            i += set;
            continue;
        }
        /* Hiew writes a local address with a dot. */
        if (numbers && c == '.' && !is_word_char(last) && i + 1 < length &&
            isdigit((unsigned char)text[i + 1])) {
            i++;
            continue;
        }
        if (!is_word_char(c)) {
            out[size++] = c;
            i++;
            continue;
        }
        char *word = out + size;
        size_t count = 0;
        while (i < length && is_word_char((char)tolower((unsigned char)text[i])))
            word[count++] = (char)tolower((unsigned char)text[i++]);
        size += count;
        /* After a wildcard, the digits can be the end of a longer number. */
        int is_part = is_pattern && size > count && strchr("*?}", last);
        if (!numbers || !isdigit((unsigned char)word[0]) || is_part)
            continue;
        uint64_t decimal;
        if (parse_decimal(word, count, &decimal)) {
            char digits[20];
            count = 0;
            do {
                digits[count++] = "0123456789abcdef"[decimal % 16];
            } while (decimal /= 16);
            word[0] = '0';
            word[1] = 'x';
            for (size_t k = 0; k < count; ++k)
                word[2 + k] = digits[count - 1 - k];
            size = (size_t)(word - out) + 2 + count;
            continue;
        }
        size_t from = count > 1 && word[1] == 'x' && word[0] == '0' ? 2 : 0;
        size_t end = count > 2 && !from && word[count - 1] == 'h' ? count - 1 : count;
        size_t valid = from;
        while (valid < end && is_hex_digit(word[valid]))
            valid++;
        if (valid != end || from == end)
            continue;
        while (from + 1 < end && word[from] == '0')
            from++;
        memmove(word + 2, word + from, end - from);
        word[0] = '0';
        word[1] = 'x';
        size = (size_t)(word - out) + 2 + (end - from);
    }
    out[size] = '\0';
    return size;
}

/* A pattern in the form that canonical_instruction() gives. */
typedef struct patternPart {
    const char *ptr;
    size_t      len;
} patternPart;

static int pattern_matches(const patternPart *part, const char *insn_text) {
    char clean[DISASSEMBLED_BUFFER_SIZE], text[CANONICAL_SIZE(DISASSEMBLED_BUFFER_SIZE)];
    size_t length = analysis_strip_comment(insn_text, clean, sizeof(clean));
    length = canonical_instruction(clean, length, 0, text);
    return wildcard_match_n(part->ptr, part->len, text, length, 1);
}

int analysis_match_instruction_text(const char *pattern, const char *insn_text) {
    if (!pattern || !insn_text)
        return 0;
    const char *p = pattern;
    size_t plen = strlen(p);
    while (plen && is_ascii_space((unsigned char)*p)) {
        p++;
        plen--;
    }
    while (plen && is_ascii_space((unsigned char)p[plen - 1]))
        plen--;
    if (!plen)
        return 0;
    char *canonical = malloc(CANONICAL_SIZE(plen));
    if (!canonical)
        return 0;
    patternPart part = {canonical, canonical_instruction(p, plen, 1, canonical)};
    int matched = pattern_matches(&part, insn_text);
    free(canonical);
    return matched;
}

/* The parts point into storage, which needs CANONICAL_SIZE bytes for the pattern. */
static int split_insn_pattern(const char *pattern, char *storage,
                              patternPart parts[ANALYSIS_SEQ_MAX_PARTS],
                              size_t *part_count) {
    *part_count = 0;
    if (!pattern || !pattern[0])
        return 0;
    const char *cur = pattern;
    for (;;) {
        const char *slash = strchr(cur, '/');
        const char *seg = cur;
        size_t len = slash ? (size_t)(slash - cur) : strlen(cur);
        while (len && is_ascii_space((unsigned char)*seg)) {
            seg++;
            len--;
        }
        while (len && is_ascii_space((unsigned char)seg[len - 1]))
            len--;
        if (!len || *part_count >= ANALYSIS_SEQ_MAX_PARTS)
            return 0;
        patternPart part = {storage, canonical_instruction(seg, len, 1, storage)};
        storage += part.len + 1;
        parts[(*part_count)++] = part;
        if (!slash)
            break;
        cur = slash + 1;
    }
    return *part_count > 0;
}

void analysis_insn_match_list_free(insnMatchList *list) {
    if (!list)
        return;
    free(list->items);
    *list = (insnMatchList){0};
}

static int insn_match_append(insnMatchList *list, const insnMatch *item) {
    if (list->count == list->capacity) {
        size_t next_cap = list->capacity ? list->capacity * 2 : 16;
        if (next_cap < list->capacity || next_cap > SIZE_MAX / sizeof(*list->items))
            return 0;
        insnMatch *grown = realloc(list->items, next_cap * sizeof(*grown));
        if (!grown)
            return 0;
        list->items = grown;
        list->capacity = next_cap;
    }
    list->items[list->count++] = *item;
    return 1;
}

typedef struct insnSearchCtx {
    patternPart        parts[ANALYSIS_SEQ_MAX_PARTS];
    size_t             part_count;
    disassemblerRow    ring[ANALYSIS_SEQ_MAX_PARTS];
    size_t             ring_count;
    size_t             ring_next;
    size_t             region_end;
    size_t             total_bytes;
    size_t             max_matches;
    insnMatchList     *out;
    analysisProgressFn progress;
    void              *progress_ctx;
    int                oom;
} insnSearchCtx;

static int insn_search_visit(const disassemblerRow *row, void *ctx) {
    insnSearchCtx *s = ctx;
    if (row->start_byte >= s->region_end)
        return 0;
    if (s->progress && !s->progress(row->start_byte, s->total_bytes, s->progress_ctx)) {
        s->out->aborted = 1;
        s->out->break_offset = row->start_byte;
        analysis_record_break(row->start_byte);
        return 0;
    }

    s->ring[s->ring_next] = *row;
    s->ring_next = (s->ring_next + 1) % s->part_count;
    if (s->ring_count < s->part_count)
        s->ring_count++;

    if (s->ring_count == s->part_count) {
        int all_match = 1;
        for (size_t k = 0; k < s->part_count; ++k) {
            const disassemblerRow *r = &s->ring[(s->ring_next + k) % s->part_count];
            if (!pattern_matches(&s->parts[k], r->diss_str)) {
                all_match = 0;
                break;
            }
        }
        if (all_match) {
            const disassemblerRow *first = &s->ring[s->ring_next % s->part_count];
            const disassemblerRow *last = &s->ring[(s->ring_next + s->part_count - 1) % s->part_count];
            insnMatch match = {
                .offset = first->start_byte,
                .end_offset = last->end_byte,
                .next_offset = first->end_byte,
                .address = first->address,
                .insn_count = s->part_count,
            };
            size_t pos = 0;
            for (size_t k = 0; k < s->part_count && pos < sizeof(match.text) - 1; ++k) {
                if (k) {
                    const char sep[] = " / ";
                    size_t avail = sizeof(match.text) - 1 - pos;
                    size_t n = sizeof(sep) - 1 < avail ? sizeof(sep) - 1 : avail;
                    memcpy(match.text + pos, sep, n);
                    pos += n;
                }
                const disassemblerRow *r = &s->ring[(s->ring_next + k) % s->part_count];
                char clean[DISASSEMBLED_BUFFER_SIZE];
                size_t clen = analysis_strip_comment(r->diss_str, clean, sizeof(clean));
                size_t avail = sizeof(match.text) - 1 - pos;
                size_t n = clen < avail ? clen : avail;
                if (n) {
                    memcpy(match.text + pos, clean, n);
                    pos += n;
                }
            }
            match.text[pos] = '\0';
            if (!insn_match_append(s->out, &match)) {
                s->oom = 1;
                return 0;
            }
            if (s->max_matches && s->out->count >= s->max_matches) {
                s->out->truncated = 1;
                return 0;
            }
        }
    }

    if (row->end_byte >= s->region_end)
        return 0;
    return 1;
}

typedef struct insnByteStepCtx {
    const patternPart *parts;
    size_t             part_count;
    size_t             region_end;
    size_t             matched;
    disassemblerRow    rows[ANALYSIS_SEQ_MAX_PARTS];
} insnByteStepCtx;

static int match_from_pos_visit(const disassemblerRow *row, void *ctx) {
    insnByteStepCtx *m = ctx;
    if (row->start_byte >= m->region_end || row->end_byte > m->region_end)
        return 0;
    if (!pattern_matches(&m->parts[m->matched], row->diss_str))
        return 0;
    m->rows[m->matched++] = *row;
    if (m->matched >= m->part_count || row->end_byte >= m->region_end)
        return 0;
    return 1;
}

int analysis_search_instructions(size_t from, const char *pattern,
                                 size_t max_matches, insnMatchList *out,
                                 analysisProgressFn progress, void *ctx) {
    if (!out)
        return 0;
    *out = (insnMatchList){0};

    insnSearchCtx sctx = {
        .total_bytes = global_cfg.num_bytes,
        .max_matches = max_matches,
        .out = out,
        .progress = progress,
        .progress_ctx = ctx,
    };
    if (!pattern)
        return 0;
    char *storage = malloc(CANONICAL_SIZE(strlen(pattern)));
    if (!storage || !split_insn_pattern(pattern, storage, sctx.parts, &sctx.part_count)) {
        free(storage);
        return 0;
    }
    if (!global_cfg.fp || !global_cfg.num_bytes || from >= global_cfg.num_bytes) {
        free(storage);
        return 1;
    }

    binaryRegion *regions = NULL;
    size_t region_count = 0;
    if (!collect_scan_regions(1, &regions, &region_count)) {
        free(storage);
        return 0;
    }

    int saved_nops = global_cfg.pack_nops;
    int saved_int3 = global_cfg.pack_int3;
    global_cfg.pack_nops = 0;
    global_cfg.pack_int3 = 0;

    for (size_t i = 0; i < region_count; ++i) {
        size_t r_start = regions[i].offset;
        size_t r_end = regions[i].offset + regions[i].size;
        if (r_end <= from)
            continue;
        size_t start = from > r_start ? from : r_start;
        if (byte_step) {
            for (size_t pos = start; pos < r_end; ++pos) {
                if (progress && !progress(pos, global_cfg.num_bytes, ctx)) {
                    out->aborted = 1;
                    out->break_offset = pos;
                    analysis_record_break(pos);
                    break;
                }
                insnByteStepCtx mctx = {
                    .parts = sctx.parts,
                    .part_count = sctx.part_count,
                    .region_end = r_end,
                };
                disassemble_scan(pos, match_from_pos_visit, &mctx);
                if (mctx.matched == sctx.part_count) {
                    insnMatch match = {
                        .offset = pos,
                        .end_offset = mctx.rows[sctx.part_count - 1].end_byte,
                        .next_offset = pos + 1,
                        .address = mctx.rows[0].address,
                        .insn_count = sctx.part_count,
                    };
                    size_t tpos = 0;
                    for (size_t k = 0; k < sctx.part_count && tpos < sizeof(match.text) - 1; ++k) {
                        if (k) {
                            const char sep[] = " / ";
                            size_t avail = sizeof(match.text) - 1 - tpos;
                            size_t n = sizeof(sep) - 1 < avail ? sizeof(sep) - 1 : avail;
                            memcpy(match.text + tpos, sep, n);
                            tpos += n;
                        }
                        char clean[DISASSEMBLED_BUFFER_SIZE];
                        size_t clen = analysis_strip_comment(mctx.rows[k].diss_str, clean, sizeof(clean));
                        size_t avail = sizeof(match.text) - 1 - tpos;
                        size_t n = clen < avail ? clen : avail;
                        if (n) {
                            memcpy(match.text + tpos, clean, n);
                            tpos += n;
                        }
                    }
                    match.text[tpos] = '\0';
                    if (!insn_match_append(out, &match)) {
                        sctx.oom = 1;
                        break;
                    }
                    if (max_matches && out->count >= max_matches) {
                        out->truncated = 1;
                        break;
                    }
                }
            }
        } else {
            sctx.ring_count = 0;
            sctx.ring_next = 0;
            sctx.region_end = r_end;
            disassemble_scan(start, insn_search_visit, &sctx);
        }
        if (sctx.oom || out->aborted || out->truncated)
            break;
    }

    global_cfg.pack_nops = saved_nops;
    global_cfg.pack_int3 = saved_int3;
    free(regions);
    free(storage);

    if (sctx.oom) {
        analysis_insn_match_list_free(out);
        return 0;
    }
    return 1;
}

/* --- Interactive F6 / Ctrl-F6 Refer browser --- */

void analysis_refer_open_at(size_t target_offset) {
    register_cleanup();
    analysis_xref_list_free(&refer_list);
    refer_next_index = 0;
    global_cfg.refer_choice = 0;
    global_cfg.statusmsg[0] = '\0';

    if (!global_cfg.fp || !global_cfg.num_bytes) {
        editor_set_status_message("No file open");
        return;
    }

    refer_target_offset = target_offset < global_cfg.num_bytes
        ? target_offset : global_cfg.num_bytes - 1;
    refer_target_addr = (uint64_t)refer_target_offset;
    (void)addressing_offset_to_local(refer_target_offset, &refer_target_addr);

    file_refresh();
    analysisProgressState prog = {.label = "Scanning xrefs"};
    if (!analysis_find_xrefs(refer_target_addr, refer_target_offset,
                             &refer_list, ANALYSIS_REFER_MAX,
                             analysis_interactive_progress, &prog)) {
        editor_set_status_message("Failed to scan cross-references");
        return;
    }
    if (refer_list.aborted) {
        editor_set_status_message("Xref scan aborted at %zx (%zu found; F7-F10 returns)",
                                  refer_list.break_offset, refer_list.count);
        if (!refer_list.count)
            return;
    }
    global_cfg.refer_browser = 1;
}

void analysis_refer_open(void) {
    if (!global_cfg.fp || !global_cfg.num_bytes) {
        analysis_refer_open_at(0);
        return;
    }
    size_t target = global_cfg.cur_byte < global_cfg.num_bytes
        ? global_cfg.cur_byte : global_cfg.num_bytes - 1;
    analysis_refer_open_at(target);
}

void analysis_refer_close(void) {
    global_cfg.refer_browser = 0;
}

int analysis_refer_next(void) {
    if (!refer_list.count) {
        editor_set_status_message("No xrefs; press F6 to find references");
        return 0;
    }
    if (refer_next_index >= refer_list.count)
        refer_next_index = 0;
    const xrefEntry *entry = &refer_list.items[refer_next_index];
    size_t idx = refer_next_index;
    refer_next_index = (refer_next_index + 1) % refer_list.count;

    if (entry->offset < global_cfg.num_bytes) {
        addressing_jump_push(global_cfg.cur_byte);
        global_cfg.disasm_sync_active = 0;
        global_cfg.cur_byte = entry->offset;
        switch_mode();
    }
    global_cfg.refer_browser = 0;
    editor_set_status_message("Xref %zu/%zu [%s] at %zx (BkSp returns)",
                              idx + 1, refer_list.count,
                              analysis_xref_kind_name(entry->kind), entry->offset);
    return 1;
}

void analysis_refer_keypress(int key) {
    switch (key) {
        case '\x1b':
        case F6_KEY:
            analysis_refer_close();
            return;
        case CTRL_F6:
            analysis_refer_next();
            return;
        case '\r':
        case '\n':
            if (refer_list.count && global_cfg.refer_choice < refer_list.count) {
                size_t idx = global_cfg.refer_choice;
                size_t target = refer_list.items[idx].offset;
                xrefKind kind = refer_list.items[idx].kind;
                refer_next_index = (idx + 1) % refer_list.count;
                if (target < global_cfg.num_bytes) {
                    addressing_jump_push(global_cfg.cur_byte);
                    global_cfg.disasm_sync_active = 0;
                    global_cfg.cur_byte = target;
                    switch_mode();
                }
                analysis_refer_close();
                editor_set_status_message("Xref %zu/%zu [%s] at %zx (BkSp returns)",
                                          idx + 1, refer_list.count,
                                          analysis_xref_kind_name(kind), target);
            } else {
                analysis_refer_close();
            }
            return;
    }
    global_cfg.refer_choice = editor_menu_choice(global_cfg.refer_choice,
                                                 refer_list.count, key);
}

static void append_line(append_buffer *ab, const char *text, size_t width) {
    size_t length = strlen(text);
    for (size_t i = 0; i < length && i < width; ++i) {
        unsigned char byte = (unsigned char)text[i];
        char cell = byte >= 32 && byte < 127 ? (char)byte : '?';
        if (i + 1 == width && length > width)
            cell = '~';
        append_to_buffer(ab, &cell, 1);
    }
}

void analysis_refer_draw(append_buffer *ab) {
    size_t count = refer_list.count;
    size_t visible_rows = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t choice = global_cfg.refer_choice;
    if (count && choice >= count)
        choice = count - 1;
    size_t first = choice / visible_rows * visible_rows;

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            char title[192];
            snprintf(title, sizeof(title),
                     "References to 0x%" PRIx64 " (%zx) %zu/%zu%s%s",
                     refer_target_addr, refer_target_offset,
                     count ? choice + 1 : 0, count,
                     refer_list.truncated ? "+" : "",
                     refer_list.aborted ? " [aborted]" : "");
            append_line(ab, title, global_cfg.screencols);
        } else if (!count && y == 1) {
            append_line(ab, "No cross-references found", global_cfg.screencols);
        } else if (first + y - 1 < count) {
            size_t idx = first + y - 1;
            const xrefEntry *entry = &refer_list.items[idx];
            int highlight = idx == choice;
            char offset_str[24];
            editor_format_offset(offset_str, sizeof(offset_str), entry->offset, 0);
            char prefix[48];
            snprintf(prefix, sizeof(prefix), "%s%s %-4s ",
                     highlight ? "> " : "  ",
                     offset_str,
                     analysis_xref_kind_name(entry->kind));
            size_t prefix_len = strlen(prefix);
            if (highlight)
                append_to_buffer(ab, "\x1b[7m", 4);
            append_line(ab, prefix, global_cfg.screencols);
            if (global_cfg.screencols > prefix_len)
                append_line(ab, entry->context, global_cfg.screencols - prefix_len);
            if (highlight)
                append_to_buffer(ab, "\x1b[m", 3);
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

const char *analysis_refer_message(void) {
    return global_cfg.screencols < 48
        ? "Enter go | ^F6 next | Esc close"
        : "Up/Down j/k | Enter jump | Ctrl-F6 next xref | Esc close";
}

/* --- Interactive F7-F7 instruction sequence search --- */

int analysis_run_insn_search(size_t from, const char *pattern) {
    if (!pattern || !pattern[0]) {
        editor_set_status_message("Enter instruction pattern (e.g. push * / call *)");
        return 0;
    }
    file_refresh();
    insnMatchList list = {0};
    analysisProgressState prog = {.label = "Searching instructions"};
    if (!analysis_search_instructions(from, pattern, 1, &list,
                                      analysis_interactive_progress, &prog)) {
        editor_set_status_message("Invalid instruction pattern (1..%d parts separated by /)",
                                  ANALYSIS_SEQ_MAX_PARTS);
        return 0;
    }
    if (list.aborted) {
        size_t brk = list.break_offset;
        analysis_insn_match_list_free(&list);
        editor_set_status_message("Search aborted at %zx (F7-F10 returns)", brk);
        return 0;
    }
    if (!list.count) {
        analysis_insn_match_list_free(&list);
        editor_set_status_message("Instruction sequence not found from %zx", from);
        return 0;
    }
    size_t target = list.items[0].offset;
    size_t parts = list.items[0].insn_count;
    analysis_insn_match_list_free(&list);

    if (target != global_cfg.cur_byte)
        addressing_jump_push(global_cfg.cur_byte);
    global_cfg.disasm_sync_active = 0;
    global_cfg.cur_byte = target;
    switch_mode();
    editor_set_status_message("Found %zu-insn sequence at %zx", parts, target);
    return 1;
}

static int store_row_end(const disassemblerRow *row, void *context) {
    *(size_t *)context = row->end_byte;
    return 0;
}

/* End of the instruction at offset, without packing NOPs, as the search reads it. */
static size_t instruction_end(size_t offset) {
    size_t end = global_cfg.num_bytes;
    int nops = global_cfg.pack_nops, int3 = global_cfg.pack_int3;
    global_cfg.pack_nops = global_cfg.pack_int3 = 0;
    disassemble_scan(offset, store_row_end, &end);
    global_cfg.pack_nops = nops;
    global_cfg.pack_int3 = int3;
    return end;
}

int analysis_repeat_insn_search(void) {
    if (!global_cfg.search_input_length) {
        editor_set_status_message("No previous instruction search; F7-F7 enters a pattern");
        return 0;
    }
    size_t next = byte_step
        ? (global_cfg.cur_byte < global_cfg.num_bytes ? global_cfg.cur_byte + 1 : global_cfg.num_bytes)
        : instruction_end(global_cfg.cur_byte);
    if (next >= global_cfg.num_bytes) {
        editor_set_status_message("Instruction sequence not found after %zx",
                                  global_cfg.cur_byte);
        return 0;
    }
    return analysis_run_insn_search(next, global_cfg.search_input);
}
