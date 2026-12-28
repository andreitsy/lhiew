#include "lhiew/types.h"
#include "lhiew/color_markers.h"
#include "lhiew/block.h"
#include "lhiew/editor.h"
#include "lhiew/input.h"
#include "lhiew/addressing.h"
#include "lhiew/render.h"
#include "lhiew/sidecar.h"
#include "lhiew/terminal.h"
#include "byte_reader.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CMARKERS_HEADER_SIZE  16u
#define CMARKERS_RECORD_SIZE  12u
#define CMARKERS_VERSION_MAJ  0x08u
#define CMARKERS_VERSION_MIN  0x32u

static const char CMARKERS_MAGIC[13] = "HiewCMarkers";

typedef struct colorPaletteEntry {
    uint8_t     attr;
    const char *name;
} colorPaletteEntry;

static const colorPaletteEntry COLOR_PALETTE[COLOR_PALETTE_COUNT] = {
    { 0x0Cu, "Bright Red"        },
    { 0x0Au, "Bright Green"      },
    { 0x0Eu, "Bright Yellow"     },
    { 0x09u, "Bright Blue"       },
    { 0x0Du, "Bright Magenta"    },
    { 0x0Bu, "Bright Cyan"       },
    { 0x0Fu, "Bright White"      },
    { 0x06u, "Yellow"            },
    { 0x4Fu, "White on Red"      },
    { 0x2Fu, "White on Green"    },
    { 0x60u, "Black on Yellow"   },
    { 0x1Fu, "White on Blue"     },
    { 0x5Fu, "White on Magenta"  },
    { 0x30u, "Black on Cyan"     },
    { 0x70u, "Black on White"    },
    { 0x4Eu, "Yellow on Red"     },
};

/* VGA/DOS color index (0..7) -> ANSI SGR color offset (0..7). */
static const uint8_t VGA_TO_ANSI[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };

static colorMarker markers[COLOR_MARKERS_MAX];
static colorMarker scratch[COLOR_MARKERS_MAX];
static size_t marker_count;
static size_t auto_color_index;
static int sidecar_unsafe;      /* The sidecar exists but could not be loaded. */

static void write_le64(uint8_t *p, uint64_t value) {
    for (size_t i = 0; i < 8; ++i)
        p[i] = (uint8_t)((value >> (i * 8)) & 0xFFu);
}

static int push_marker(colorMarker *dst, size_t *out,
                       uint64_t offset, uint64_t length, uint8_t color) {
    if (!length || !color)
        return 1;
    if (*out > 0) {
        colorMarker *prev = &dst[*out - 1];
        if (prev->color == color && prev->offset + prev->length == offset) {
            prev->length += length;
            return 1;
        }
    }
    if (*out >= COLOR_MARKERS_MAX)
        return 0;
    dst[(*out)++] = (colorMarker){
        .offset = offset,
        .length = length,
        .color = color,
    };
    return 1;
}

static int merge_marker(colorMarker *list, size_t *count,
                        uint64_t offset, uint64_t length, uint8_t color) {
    if (!length || !color)
        return 0;
    if (length > UINT64_MAX - offset)
        length = UINT64_MAX - offset;
    if (!length)
        return 0;
    uint64_t start = offset;
    uint64_t end = offset + length;
    size_t out = 0;
    int inserted = 0;

    for (size_t i = 0; i < *count; ++i) {
        uint64_t ms = list[i].offset;
        uint64_t me = ms + list[i].length;
        uint8_t mc = list[i].color;

        if (me <= start) {
            if (!push_marker(scratch, &out, ms, me - ms, mc))
                return 0;
            continue;
        }
        if (ms >= end) {
            if (!inserted) {
                if (!push_marker(scratch, &out, start, end - start, color))
                    return 0;
                inserted = 1;
            }
            if (!push_marker(scratch, &out, ms, me - ms, mc))
                return 0;
            continue;
        }
        if (ms < start) {
            if (!push_marker(scratch, &out, ms, start - ms, mc))
                return 0;
        }
        if (!inserted) {
            if (!push_marker(scratch, &out, start, end - start, color))
                return 0;
            inserted = 1;
        }
        if (me > end) {
            if (!push_marker(scratch, &out, end, me - end, mc))
                return 0;
        }
    }
    if (!inserted) {
        if (!push_marker(scratch, &out, start, end - start, color))
            return 0;
    }
    memcpy(list, scratch, out * sizeof(*list));
    *count = out;
    return 1;
}

void color_markers_clear(void) {
    marker_count = 0;
    auto_color_index = 0;
    sidecar_unsafe = 0;
}

size_t color_markers_count(void) {
    return marker_count;
}

const colorMarker *color_markers_get(size_t index) {
    return index < marker_count ? &markers[index] : NULL;
}

int color_markers_add(uint64_t offset, uint64_t length, uint8_t color) {
    return merge_marker(markers, &marker_count, offset, length, color);
}

int color_markers_remap(const offsetSpan *spans, size_t count) {
    if (!marker_count)
        return 1;
    colorMarker *moved = calloc(COLOR_MARKERS_MAX, sizeof(*moved));
    if (!moved)
        return 0;
    size_t moved_count = 0;
    int complete = 1;
    for (size_t i = 0; i < marker_count; ++i) {
        uint64_t start = markers[i].offset, end = start + markers[i].length;
        for (size_t j = 0; j < count; ++j) {
            uint64_t from = spans[j].from, to = from + spans[j].length;
            uint64_t first = start > from ? start : from;
            uint64_t last = end < to ? end : to;
            if (first < last && !merge_marker(moved, &moved_count, spans[j].to + (first - from),
                                              last - first, markers[i].color))
                complete = 0;
        }
    }
    int changed = moved_count != marker_count;
    for (size_t i = 0; !changed && i < marker_count; ++i)
        changed = moved[i].offset != markers[i].offset || moved[i].length != markers[i].length;
    memcpy(markers, moved, moved_count * sizeof(*markers));
    marker_count = moved_count;
    free(moved);
    return (!changed || color_markers_save(NULL)) && complete;
}

/* Return index of marker covering offset, or marker_count if none. */
static size_t find_marker_at(uint64_t offset) {
    size_t lo = 0;
    size_t hi = marker_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        uint64_t start = markers[mid].offset;
        uint64_t end = start + markers[mid].length;
        if (offset < start)
            hi = mid;
        else if (offset >= end)
            lo = mid + 1;
        else
            return mid;
    }
    return marker_count;
}

int color_markers_remove_at(uint64_t offset) {
    size_t index = find_marker_at(offset);
    if (index >= marker_count)
        return 0;
    if (index + 1 < marker_count) {
        memmove(&markers[index], &markers[index + 1],
                (marker_count - index - 1) * sizeof(*markers));
    }
    marker_count--;
    return 1;
}

uint8_t color_markers_color_at(uint64_t offset) {
    size_t index = find_marker_at(offset);
    return index < marker_count ? markers[index].color : 0;
}

uint8_t color_markers_color_range(uint64_t start, uint64_t end) {
    if (start >= end || !marker_count)
        return 0;
    /* Find first marker whose end > start. */
    size_t lo = 0;
    size_t hi = marker_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (markers[mid].offset + markers[mid].length <= start)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < marker_count && markers[lo].offset < end)
        return markers[lo].color;
    return 0;
}

size_t color_markers_ansi(uint8_t color, char *buf, size_t buf_size) {
    if (!color || !buf || !buf_size)
        return 0;
    unsigned int fg_vga = color & 0x0Fu;
    unsigned int bg_vga = (unsigned int)(color >> 4) & 0x0Fu;
    unsigned int fg = (fg_vga >= 8u ? 90u : 30u) + VGA_TO_ANSI[fg_vga & 7u];
    int written;
    if (bg_vga) {
        unsigned int bg = (bg_vga >= 8u ? 100u : 40u) + VGA_TO_ANSI[bg_vga & 7u];
        written = snprintf(buf, buf_size, "\x1b[%u;%um", bg, fg);
    } else {
        written = snprintf(buf, buf_size, "\x1b[%um", fg);
    }
    if (written < 0 || (size_t)written >= buf_size) {
        buf[0] = '\0';
        return 0;
    }
    return (size_t)written;
}

int color_markers_next(void) {
    uint64_t current = (uint64_t)global_cfg.cur_byte;
    for (size_t i = 0; i < marker_count; ++i) {
        if (markers[i].offset > current &&
            (!global_cfg.num_bytes || markers[i].offset < (uint64_t)global_cfg.num_bytes) &&
            markers[i].offset <= SIZE_MAX) {
            global_cfg.cur_byte = (size_t)markers[i].offset;
            switch_mode();
            editor_set_status_message("Color marker at %zx", global_cfg.cur_byte);
            return 1;
        }
    }
    editor_set_status_message("No next color marker");
    return 0;
}

int color_markers_prev(void) {
    uint64_t current = (uint64_t)global_cfg.cur_byte;
    for (size_t i = marker_count; i > 0; --i) {
        uint64_t off = markers[i - 1].offset;
        if (off < current &&
            (!global_cfg.num_bytes || off < (uint64_t)global_cfg.num_bytes) &&
            off <= SIZE_MAX) {
            global_cfg.cur_byte = (size_t)off;
            switch_mode();
            editor_set_status_message("Color marker at %zx", global_cfg.cur_byte);
            return 1;
        }
    }
    editor_set_status_message("No previous color marker");
    return 0;
}

int color_markers_load(const char *path) {
    if (!path) {
        char *sidecar = sidecar_path(".cmarkers");
        if (!sidecar)
            return 0;
        errno = 0;
        int loaded = color_markers_load(sidecar);
        sidecar_unsafe = !loaded && errno != ENOENT;
        if (sidecar_unsafe)
            editor_set_status_message("Cannot read color markers; new ones will not be saved");
        free(sidecar);
        return loaded;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp)
        return 0;

    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        fclose(fp);
        return 0;
    }
    uint64_t size = (uint64_t)st.st_size;
    if (size < CMARKERS_HEADER_SIZE ||
        (size - CMARKERS_HEADER_SIZE) % CMARKERS_RECORD_SIZE != 0) {
        fclose(fp);
        return 0;
    }

    uint8_t header[CMARKERS_HEADER_SIZE];
    if (fread(header, 1, sizeof(header), fp) != sizeof(header) ||
        memcmp(header, CMARKERS_MAGIC, sizeof(CMARKERS_MAGIC)) != 0 ||
        header[14] != CMARKERS_VERSION_MAJ ||
        header[15] != CMARKERS_VERSION_MIN) {
        fclose(fp);
        return 0;
    }

    uint64_t record_count = (size - CMARKERS_HEADER_SIZE) / CMARKERS_RECORD_SIZE;
    colorMarker *loaded = calloc(COLOR_MARKERS_MAX, sizeof(*loaded));
    if (!loaded) {
        fclose(fp);
        return 0;
    }
    size_t loaded_count = 0;
    int ok = 1;
    for (uint64_t i = 0; i < record_count; ++i) {
        uint8_t rec[CMARKERS_RECORD_SIZE];
        if (fread(rec, 1, sizeof(rec), fp) != sizeof(rec)) {
            ok = 0;
            break;
        }
        uint64_t offset = read_le64(rec);
        uint8_t color = rec[8];
        uint64_t length = (uint64_t)rec[9] |
                          ((uint64_t)rec[10] << 8) |
                          ((uint64_t)rec[11] << 16);
        if (!length || !color || offset > UINT64_MAX - length) {
            ok = 0;
            break;
        }
        if (!merge_marker(loaded, &loaded_count, offset, length, color)) {
            ok = 0;
            break;
        }
    }
    fclose(fp);

    if (ok) {
        memcpy(markers, loaded, loaded_count * sizeof(*markers));
        marker_count = loaded_count;
    }
    free(loaded);
    return ok;
}

static int write_markers(FILE *fp, const void *context) {
    (void)context;
    uint8_t header[CMARKERS_HEADER_SIZE] = {0};
    memcpy(header, CMARKERS_MAGIC, sizeof(CMARKERS_MAGIC));
    header[14] = CMARKERS_VERSION_MAJ;
    header[15] = CMARKERS_VERSION_MIN;
    if (fwrite(header, 1, sizeof(header), fp) != sizeof(header))
        return 0;
    for (size_t i = 0; i < marker_count; ++i) {
        uint64_t pos = markers[i].offset;
        uint64_t rem = markers[i].length;
        while (rem > 0) {
            uint32_t chunk = rem > COLOR_MARKER_MAX_LEN
                ? COLOR_MARKER_MAX_LEN : (uint32_t)rem;
            uint8_t rec[CMARKERS_RECORD_SIZE];
            write_le64(rec, pos);
            rec[8] = markers[i].color;
            rec[9] = (uint8_t)(chunk & 0xFFu);
            rec[10] = (uint8_t)((chunk >> 8) & 0xFFu);
            rec[11] = (uint8_t)((chunk >> 16) & 0xFFu);
            if (fwrite(rec, 1, sizeof(rec), fp) != sizeof(rec))
                return 0;
            pos += chunk;
            rem -= chunk;
        }
    }
    return 1;
}

int color_markers_save(const char *path) {
    if (path)
        return sidecar_replace(path, write_markers, NULL);
    char *sidecar = sidecar_path(".cmarkers");
    int ok = 0;
    if (!sidecar)
        errno = EINVAL;
    else if (sidecar_unsafe)
        errno = EBADMSG;
    else
        ok = sidecar_replace(sidecar, write_markers, NULL);
    int error = errno;
    free(sidecar);
    errno = error;
    return ok;
}

/* Report a change to the markers, and save it when the file has a sidecar. */
static void report_change(const char *message) {
    char *sidecar = sidecar_path(".cmarkers");
    int saved = !sidecar || color_markers_save(NULL);
    int error = errno;
    free(sidecar);
    if (saved)
        editor_set_status_message("%s", message);
    else if (sidecar_unsafe)
        editor_set_status_message("%s; not saved: .cmarkers file is damaged", message);
    else
        editor_set_status_message("%s; not saved: %s", message, strerror(error));
}

static void apply_palette_to_block(size_t choice) {
    size_t start = 0, end = 0;
    if (!block_bounds(&start, &end)) {
        editor_set_status_message("No block marked; press * to mark a block");
        return;
    }
    const colorPaletteEntry *entry = &COLOR_PALETTE[choice % COLOR_PALETTE_COUNT];
    uint64_t length = (uint64_t)(end - start) + 1u;
    if (!color_markers_add((uint64_t)start, length, entry->attr)) {
        editor_set_status_message("Color marker table full (%d max)", COLOR_MARKERS_MAX);
        return;
    }
    block_clear();
    char message[64];
    snprintf(message, sizeof(message), "Color marker applied: %s", entry->name);
    report_change(message);
}

void color_markers_toggle_or_pick(void) {
    if (!block_has_selection()) {
        if (color_markers_remove_at((uint64_t)global_cfg.cur_byte)) {
            report_change("Color marker removed");
        } else {
            editor_set_status_message("No block marked; press * to mark a block");
        }
        return;
    }
    color_picker_open();
}

void color_markers_assign_random(void) {
    if (!block_has_selection()) {
        editor_set_status_message("No block marked; press * to mark a block");
        return;
    }
    size_t choice = auto_color_index % COLOR_PALETTE_COUNT;
    auto_color_index = (choice + 1) % COLOR_PALETTE_COUNT;
    apply_palette_to_block(choice);
}

void color_picker_open(void) {
    global_cfg.color_picker = 1;
    if (global_cfg.color_picker_choice >= COLOR_PALETTE_COUNT)
        global_cfg.color_picker_choice = 0;
    global_cfg.statusmsg[0] = '\0';
}

void color_picker_keypress(int key) {
    if (key == '\x1b') {
        global_cfg.color_picker = 0;
        return;
    }
    if (key == '\r' || key == '\n') {
        global_cfg.color_picker = 0;
        apply_palette_to_block(global_cfg.color_picker_choice);
        return;
    }
    if (key == ARROW_LEFT || key == 'h') {
        if (global_cfg.color_picker_choice > 0)
            global_cfg.color_picker_choice--;
        return;
    }
    if (key == ARROW_RIGHT || key == 'l') {
        if (global_cfg.color_picker_choice + 1 < COLOR_PALETTE_COUNT)
            global_cfg.color_picker_choice++;
        return;
    }
    global_cfg.color_picker_choice = editor_menu_choice(
        global_cfg.color_picker_choice, COLOR_PALETTE_COUNT, key);
}

static void append_clipped_text(append_buffer *ab, const char *text, size_t width) {
    size_t len = strlen(text);
    size_t count = len < width ? len : width;
    for (size_t i = 0; i < count; ++i) {
        char c = len > width && i + 1 == width ? '~' : text[i];
        append_to_buffer(ab, &c, 1);
    }
}

void color_picker_draw(append_buffer *ab) {
    size_t visible = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t choice = global_cfg.color_picker_choice;
    if (choice >= COLOR_PALETTE_COUNT)
        choice = COLOR_PALETTE_COUNT - 1;
    size_t first = (choice / visible) * visible;
    size_t bstart = 0, bend = 0;
    int has_block = block_bounds(&bstart, &bend);

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            char title[96];
            if (has_block) {
                snprintf(title, sizeof(title), "Color marker %zu/%d [%zx..%zx]",
                         choice + 1, COLOR_PALETTE_COUNT, bstart, bend);
            } else {
                snprintf(title, sizeof(title), "Color marker %zu/%d",
                         choice + 1, COLOR_PALETTE_COUNT);
            }
            append_clipped_text(ab, title, global_cfg.screencols);
        } else if (first + y - 1 < COLOR_PALETTE_COUNT) {
            size_t index = first + y - 1;
            const colorPaletteEntry *entry = &COLOR_PALETTE[index];
            size_t cols = global_cfg.screencols;
            char prefix[4] = { index == choice ? '>' : ' ', ' ', '\0', '\0' };
            size_t prefix_len = cols < 2 ? cols : 2;
            if (index == choice)
                append_to_buffer(ab, "\x1b[7m", 4);
            append_to_buffer(ab, prefix, prefix_len);
            if (index == choice)
                append_to_buffer(ab, "\x1b[m", 3);
            cols -= prefix_len;

            if (cols >= 6) {
                char sgr[24];
                size_t sgr_len = color_markers_ansi(entry->attr, sgr, sizeof(sgr));
                if (sgr_len)
                    append_to_buffer(ab, sgr, sgr_len);
                append_to_buffer(ab, " 90 A ", 6);
                if (sgr_len)
                    append_to_buffer(ab, "\x1b[m", 3);
                cols -= 6;
            }
            if (cols >= 1) {
                append_to_buffer(ab, " ", 1);
                cols -= 1;
            }
            if (cols) {
                if (index == choice)
                    append_to_buffer(ab, "\x1b[7m", 4);
                append_clipped_text(ab, entry->name, cols);
                if (index == choice)
                    append_to_buffer(ab, "\x1b[m", 3);
            }
        }
        append_to_buffer(ab, "\r\n", 2);
    }
}

const char *color_picker_message(void) {
    return global_cfg.screencols < 44
        ? "Arrows pick | Enter | Esc"
        : "Arrows/hjkl select | Enter apply | Esc cancel";
}
