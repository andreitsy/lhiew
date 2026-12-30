#include "lhiew/types.h"
#include "lhiew/device.h"
#include "lhiew/addressing.h"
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

#define GPT_SIGNATURE_LE          UINT64_C(0x5452415020494645) /* "EFI PART" */
#define EXT_SUPER_MAGIC           0xEF53u
#define EXT4_EXTENT_MAGIC         0xF30Au
#define EXT4_EXTENTS_FL           0x00080000u
#define EXT4_INLINE_DATA_FL       0x10000000u
#define EXT_MAX_EXTENT_DEPTH      5u

typedef enum deviceMenuTab {
    MENU_TAB_DEVICES = 0,
    MENU_TAB_VOLUME  = 1,
} deviceMenuTab;

typedef struct deviceDirFrame {
    uint64_t dir_id;
    size_t   saved_choice;
    char     name[DEVICE_FS_NAME_MAX];
} deviceDirFrame;

static deviceList          menu_devices;
static devicePartitionList menu_parts;
static deviceFsDirList     menu_dir;
static deviceMenuTab       menu_tab;
static size_t              menu_devices_choice;
static size_t              menu_part_choice;
static int                 menu_vol_in_fs;
static int                 menu_vol_raw_fs;
static size_t              menu_vol_active_part;
static uint64_t            menu_vol_offset;
static uint64_t            menu_vol_size;
static deviceFsKind        menu_vol_fs_kind;
static deviceDirFrame      menu_dir_stack[DEVICE_DIR_STACK_MAX];
static size_t              menu_dir_depth;
static int                 menu_atexit_registered;
static int                 write_prompt_from_disasm;
static uint64_t            journal_seq;

/* --- Overflow-safe 64-bit arithmetic and bounded byteSource spans --- */

static int mul_u64(uint64_t a, uint64_t b, uint64_t *out) {
    if (a && b > UINT64_MAX / a)
        return 0;
    *out = a * b;
    return 1;
}

static int add_u64(uint64_t a, uint64_t b, uint64_t *out) {
    if (b > UINT64_MAX - a)
        return 0;
    *out = a + b;
    return 1;
}

static int read_disk_span(byteSource *src, uint64_t offset, void *buf, size_t len) {
    if (!src || offset > (uint64_t)src->size || (uint64_t)len > (uint64_t)src->size - offset)
        return 0;
    return source_read(src, (size_t)offset, buf, len);
}

static int read_vol_span(byteSource *src, uint64_t vol_offset, uint64_t vol_size,
                         uint64_t rel_offset, void *buf, size_t len) {
    uint64_t abs_off = 0;
    if (rel_offset > vol_size || (uint64_t)len > vol_size - rel_offset)
        return 0;
    if (!add_u64(vol_offset, rel_offset, &abs_off))
        return 0;
    return read_disk_span(src, abs_off, buf, len);
}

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

/* --- Bounded Filesystem Detection & Directory Browsers (FAT12/16/32, ext2/3/4) --- */

const char *device_fs_kind_name(deviceFsKind kind) {
    switch (kind) {
        case DEVICE_FS_FAT12: return "FAT12";
        case DEVICE_FS_FAT16: return "FAT16";
        case DEVICE_FS_FAT32: return "FAT32";
        case DEVICE_FS_EXT2:  return "ext2";
        case DEVICE_FS_EXT3:  return "ext3";
        case DEVICE_FS_EXT4:  return "ext4";
        case DEVICE_FS_NTFS:  return "NTFS";
        case DEVICE_FS_EXFAT: return "exFAT";
        case DEVICE_FS_SWAP:  return "Swap";
        case DEVICE_FS_NONE:
        default:              return "-";
    }
}

int device_fs_is_browsable(deviceFsKind kind) {
    return kind == DEVICE_FS_FAT12 || kind == DEVICE_FS_FAT16 || kind == DEVICE_FS_FAT32 ||
           kind == DEVICE_FS_EXT2  || kind == DEVICE_FS_EXT3  || kind == DEVICE_FS_EXT4;
}

typedef struct fatVolume {
    deviceFsKind kind;
    uint64_t     vol_offset;
    uint64_t     vol_size;
    uint32_t     bytes_per_sector;
    uint32_t     sectors_per_cluster;
    uint64_t     cluster_bytes;
    uint64_t     fat_offset;
    uint64_t     fat_bytes;
    uint32_t     root_entry_count;
    uint64_t     root_dir_offset;
    uint64_t     root_dir_bytes;
    uint64_t     data_offset;
    uint64_t     cluster_count;
    uint32_t     root_cluster;
} fatVolume;

static int parse_fat_bpb(byteSource *src, uint64_t vol_offset, uint64_t vol_size,
                         fatVolume *out) {
    uint8_t boot[512];
    if (!read_vol_span(src, vol_offset, vol_size, 0, boot, sizeof(boot)))
        return 0;
    if ((boot[0] != 0xEBu && boot[0] != 0xE9u) ||
        boot[510] != 0x55u || boot[511] != 0xAAu)
        return 0;
    if (memcmp(boot + 3, "EXFAT   ", 8) == 0 || memcmp(boot + 3, "NTFS    ", 8) == 0)
        return 0;

    uint16_t bps = read_le16(boot + 11);
    if (bps != 512u && bps != 1024u && bps != 2048u && bps != 4096u)
        return 0;

    uint8_t spc = boot[13];
    if (!spc || spc > 128u || (spc & (spc - 1u)) != 0)
        return 0;

    uint16_t reserved = read_le16(boot + 14);
    uint8_t num_fats = boot[16];
    uint16_t root_entries = read_le16(boot + 17);
    uint16_t tot16 = read_le16(boot + 19);
    uint8_t media = boot[21];
    uint16_t fat16 = read_le16(boot + 22);
    uint32_t tot32 = read_le32(boot + 32);

    if (!reserved || num_fats < 1u || num_fats > 4u)
        return 0;
    if (media != 0xF0u && media < 0xF8u)
        return 0;

    uint64_t total_sectors = tot16 != 0 ? (uint64_t)tot16 : (uint64_t)tot32;
    if (!total_sectors)
        return 0;

    uint64_t fat_sectors = fat16 != 0 ? (uint64_t)fat16 : (uint64_t)read_le32(boot + 36);
    if (!fat_sectors)
        return 0;

    /* Per Microsoft FAT spec: FAT32 has fat16 == 0 and root_entries == 0;
       FAT12/16 have fat16 != 0 and root_entries != 0. */
    if (fat16 == 0 && root_entries != 0)
        return 0;
    if (fat16 != 0 && root_entries == 0)
        return 0;

    uint64_t root_dir_sectors = ((uint64_t)root_entries * 32ULL + ((uint64_t)bps - 1ULL)) / bps;
    uint64_t all_fats_sectors = 0;
    uint64_t first_data_sector = 0;
    if (!mul_u64(num_fats, fat_sectors, &all_fats_sectors) ||
        !add_u64(reserved, all_fats_sectors, &first_data_sector) ||
        !add_u64(first_data_sector, root_dir_sectors, &first_data_sector))
        return 0;
    if (total_sectors <= first_data_sector)
        return 0;

    uint64_t data_sectors = total_sectors - first_data_sector;
    uint64_t cluster_count = data_sectors / spc;
    if (!cluster_count)
        return 0;

    deviceFsKind kind;
    uint32_t root_cluster = 0;
    if (fat16 == 0) {
        /* FAT32 extended BPB layout (supports both standard >=65525-cluster volumes
           and compact FAT32 images formatted with BPB_FATSz16 == 0). */
        uint16_t fs_ver = read_le16(boot + 42);
        root_cluster = read_le32(boot + 44) & 0x0FFFFFFFu;
        if (fs_ver != 0 || root_cluster < 2u || (uint64_t)root_cluster >= cluster_count + 2ULL)
            return 0;
        kind = DEVICE_FS_FAT32;
    } else {
        if (cluster_count >= 65525ULL)
            return 0;
        kind = cluster_count < 4085ULL ? DEVICE_FS_FAT12 : DEVICE_FS_FAT16;
    }

    uint64_t fat_offset = 0, fat_bytes = 0, root_dir_sec_off = 0, root_dir_offset = 0;
    uint64_t data_offset = 0, cluster_bytes = 0;
    if (!mul_u64(reserved, bps, &fat_offset) ||
        !mul_u64(fat_sectors, bps, &fat_bytes) ||
        !add_u64(reserved, all_fats_sectors, &root_dir_sec_off) ||
        !mul_u64(root_dir_sec_off, bps, &root_dir_offset) ||
        !mul_u64(first_data_sector, bps, &data_offset) ||
        !mul_u64(bps, spc, &cluster_bytes))
        return 0;

    if (out) {
        *out = (fatVolume){
            .kind = kind,
            .vol_offset = vol_offset,
            .vol_size = vol_size,
            .bytes_per_sector = bps,
            .sectors_per_cluster = spc,
            .cluster_bytes = cluster_bytes,
            .fat_offset = fat_offset,
            .fat_bytes = fat_bytes,
            .root_entry_count = root_entries,
            .root_dir_offset = root_dir_offset,
            .root_dir_bytes = (uint64_t)root_entries * 32ULL,
            .data_offset = data_offset,
            .cluster_count = cluster_count,
            .root_cluster = root_cluster,
        };
    }
    return 1;
}

typedef struct extVolume {
    deviceFsKind kind;
    uint64_t     vol_offset;
    uint64_t     vol_size;
    uint32_t     block_size;
    uint32_t     inodes_count;
    uint64_t     blocks_count;
    uint32_t     inodes_per_group;
    uint32_t     blocks_per_group;
    uint32_t     inode_size;
    uint32_t     desc_size;
    uint32_t     rev_level;
    uint32_t     feature_compat;
    uint32_t     feature_incompat;
    uint32_t     feature_ro_compat;
    uint64_t     gdt_block;
} extVolume;

static int parse_ext_superblock(byteSource *src, uint64_t vol_offset, uint64_t vol_size,
                                extVolume *out) {
    uint8_t sb[512];
    if (!read_vol_span(src, vol_offset, vol_size, 1024u, sb, sizeof(sb)))
        return 0;
    if (read_le16(sb + 56) != EXT_SUPER_MAGIC)
        return 0;

    uint32_t inodes_count = read_le32(sb + 0);
    uint32_t blocks_lo = read_le32(sb + 4);
    uint32_t log_block_size = read_le32(sb + 24);
    uint32_t blocks_per_group = read_le32(sb + 32);
    uint32_t inodes_per_group = read_le32(sb + 40);
    uint32_t rev_level = read_le32(sb + 76);

    if (!inodes_count || inodes_count < 2u || log_block_size > 6u ||
        !blocks_per_group || !inodes_per_group)
        return 0;

    uint32_t block_size = 1024u << log_block_size;
    uint32_t inode_size = rev_level == 0 ? 128u : (uint32_t)read_le16(sb + 88);
    if (inode_size < 128u || inode_size > block_size)
        return 0;

    uint32_t compat = rev_level >= 1u ? read_le32(sb + 92) : 0u;
    uint32_t incompat = rev_level >= 1u ? read_le32(sb + 96) : 0u;
    uint32_t ro_compat = rev_level >= 1u ? read_le32(sb + 100) : 0u;

    uint32_t raw_desc = rev_level >= 1u ? (uint32_t)read_le16(sb + 254) : 0u;
    uint32_t desc_size = 32u;
    if ((incompat & 0x0080u) != 0 && raw_desc >= 64u) {
        if (raw_desc > block_size)
            return 0;
        desc_size = raw_desc;
    }

    uint64_t blocks_count = blocks_lo;
    if ((incompat & 0x0080u) != 0)
        blocks_count |= (uint64_t)read_le32(sb + 336) << 32;
    if (!blocks_count)
        return 0;

    /* Distinguish ext4 vs ext3 vs ext2 from feature masks. */
    deviceFsKind kind = DEVICE_FS_EXT2;
    if ((incompat & 0x1FFC0u) != 0 || (ro_compat & 0x3FF8u) != 0)
        kind = DEVICE_FS_EXT4;
    else if ((compat & 0x0004u) != 0 || (incompat & 0x000Cu) != 0)
        kind = DEVICE_FS_EXT3;

    if (out) {
        *out = (extVolume){
            .kind = kind,
            .vol_offset = vol_offset,
            .vol_size = vol_size,
            .block_size = block_size,
            .inodes_count = inodes_count,
            .blocks_count = blocks_count,
            .inodes_per_group = inodes_per_group,
            .blocks_per_group = blocks_per_group,
            .inode_size = inode_size,
            .desc_size = desc_size,
            .rev_level = rev_level,
            .feature_compat = compat,
            .feature_incompat = incompat,
            .feature_ro_compat = ro_compat,
            .gdt_block = block_size == 1024u ? 2ULL : 1ULL,
        };
    }
    return 1;
}

static int detect_vbr_other(byteSource *src, uint64_t vol_offset, uint64_t vol_size,
                            deviceFsKind *out) {
    uint8_t boot[512];
    if (!read_vol_span(src, vol_offset, vol_size, 0, boot, sizeof(boot)))
        return 0;
    if (boot[510] == 0x55u && boot[511] == 0xAAu) {
        if (memcmp(boot + 3, "EXFAT   ", 8) == 0) {
            *out = DEVICE_FS_EXFAT;
            return 1;
        }
        if (memcmp(boot + 3, "NTFS    ", 8) == 0) {
            *out = DEVICE_FS_NTFS;
            return 1;
        }
    }
    return 0;
}

static int detect_linux_swap(byteSource *src, uint64_t vol_offset, uint64_t vol_size) {
    static const uint32_t page_sizes[] = {4096u, 8192u, 16384u, 65536u};
    uint8_t sig[10];
    for (size_t i = 0; i < sizeof(page_sizes) / sizeof(page_sizes[0]); ++i) {
        uint64_t off = (uint64_t)page_sizes[i] - 10ULL;
        if (!read_vol_span(src, vol_offset, vol_size, off, sig, sizeof(sig)))
            continue;
        if (memcmp(sig, "SWAPSPACE2", 10) == 0 || memcmp(sig, "SWAP-SPACE", 10) == 0)
            return 1;
    }
    return 0;
}

deviceFsKind device_fs_detect(byteSource *src, uint64_t vol_offset, uint64_t vol_size) {
    if (!src || !vol_size)
        return DEVICE_FS_NONE;

    deviceFsKind vbr_kind = DEVICE_FS_NONE;
    if (detect_vbr_other(src, vol_offset, vol_size, &vbr_kind))
        return vbr_kind;

    fatVolume fat;
    if (parse_fat_bpb(src, vol_offset, vol_size, &fat))
        return fat.kind;

    extVolume ext;
    if (parse_ext_superblock(src, vol_offset, vol_size, &ext))
        return ext.kind;

    if (detect_linux_swap(src, vol_offset, vol_size))
        return DEVICE_FS_SWAP;

    return DEVICE_FS_NONE;
}

/* --- Partition Discovery (GPT & MBR + EBR chain) --- */

static int partition_list_push(devicePartitionList *list, const devicePartition *part) {
    if (list->count >= DEVICE_MAX_PARTITIONS)
        return 1;
    if (list->count == list->capacity) {
        size_t next_cap = list->capacity ? list->capacity * 2u : 8u;
        if (next_cap > DEVICE_MAX_PARTITIONS)
            next_cap = DEVICE_MAX_PARTITIONS;
        if (next_cap < list->capacity || next_cap > SIZE_MAX / sizeof(*list->items))
            return 0;
        devicePartition *grown = realloc(list->items, next_cap * sizeof(*grown));
        if (!grown)
            return 0;
        list->items = grown;
        list->capacity = next_cap;
    }
    list->items[list->count++] = *part;
    return 1;
}

void device_partition_list_free(devicePartitionList *list) {
    if (!list)
        return;
    free(list->items);
    memset(list, 0, sizeof(*list));
}

typedef struct gptGuidMap {
    uint32_t    d1;
    uint16_t    d2;
    uint16_t    d3;
    uint8_t     d4[8];
    const char *label;
} gptGuidMap;

static void format_gpt_type_guid(const uint8_t guid[16], char *out, size_t out_size) {
    static const gptGuidMap known[] = {
        {0xC12A7328u, 0xF81Fu, 0x11D2u, {0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B},
         "EFI System"},
        {0x21686148u, 0x6449u, 0x6E6Fu, {0x74, 0x4E, 0x65, 0x65, 0x64, 0x45, 0x46, 0x49},
         "BIOS Boot"},
        {0x0FC63DAFu, 0x8483u, 0x4772u, {0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4},
         "Linux filesystem"},
        {0x0657FD6Du, 0xA4ABu, 0x43C4u, {0x84, 0xE5, 0x09, 0x33, 0xC8, 0x4B, 0x4F, 0x4F},
         "Linux Swap"},
        {0xE6D6D379u, 0xF507u, 0x44C2u, {0xA2, 0x3C, 0x23, 0x8F, 0x2A, 0x3D, 0xF9, 0x28},
         "Linux LVM"},
        {0xA19D880Fu, 0x05FCu, 0x4D3Bu, {0xA0, 0x06, 0x74, 0x3F, 0x0F, 0x84, 0x91, 0x1E},
         "Linux RAID"},
        {0x933AC7E1u, 0x2EB4u, 0x4F13u, {0xB8, 0x44, 0x0E, 0x14, 0xE2, 0xAE, 0xF9, 0x15},
         "Linux Home"},
        {0x4F68BCE3u, 0xE8CDu, 0x4DB1u, {0x96, 0xE7, 0xFB, 0xCA, 0xF9, 0x84, 0xB7, 0x09},
         "Linux Root (x86-64)"},
        {0xB921B045u, 0x1DF0u, 0x41C3u, {0xAF, 0x44, 0x4C, 0x6F, 0x28, 0x0D, 0x3F, 0xAE},
         "Linux Root (ARM64)"},
        {0xEBD0A0A2u, 0xB9E5u, 0x4433u, {0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7},
         "Microsoft Basic Data"},
        {0xE3C9E316u, 0x0B5Cu, 0x4DB8u, {0x81, 0x7D, 0xF9, 0x2D, 0xF0, 0x02, 0x15, 0xAE},
         "Microsoft Reserved"},
        {0xDE94BBA4u, 0x06D1u, 0x4D40u, {0xA1, 0x6A, 0xBF, 0xD5, 0x01, 0x79, 0xD6, 0xAC},
         "Windows Recovery"},
        {0x7C3457EFu, 0x0000u, 0x11AAu, {0xAA, 0x11, 0x00, 0x30, 0x65, 0x43, 0xEC, 0xAC},
         "Apple APFS"},
        {0x48465300u, 0x0000u, 0x11AAu, {0xAA, 0x11, 0x00, 0x30, 0x65, 0x43, 0xEC, 0xAC},
         "Apple HFS+"},
    };
    uint32_t d1 = read_le32(guid + 0);
    uint16_t d2 = read_le16(guid + 4);
    uint16_t d3 = read_le16(guid + 6);
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); ++i) {
        if (d1 == known[i].d1 && d2 == known[i].d2 && d3 == known[i].d3 &&
            memcmp(guid + 8, known[i].d4, 8) == 0) {
            snprintf(out, out_size, "%s", known[i].label);
            return;
        }
    }
    snprintf(out, out_size, "GUID %08" PRIX32 "-%04" PRIX16 "-%04" PRIX16, d1, d2, d3);
}

static void decode_utf16le_ascii(const uint8_t *raw, size_t code_units,
                                 char *out, size_t out_size) {
    if (!out || !out_size)
        return;
    size_t pos = 0;
    for (size_t i = 0; i < code_units && pos + 1 < out_size; ++i) {
        uint16_t ch = read_le16(raw + i * 2u);
        if (ch == 0)
            break;
        out[pos++] = (ch >= 32u && ch < 127u) ? (char)ch : '?';
    }
    out[pos] = '\0';
}

static int try_scan_gpt_at(byteSource *src, uint32_t sector_size, devicePartitionList *out) {
    uint8_t hdr[92];
    if (!read_disk_span(src, sector_size, hdr, sizeof(hdr)))
        return 0;
    if (read_le64(hdr + 0) != GPT_SIGNATURE_LE)
        return 0;

    uint32_t header_size = read_le32(hdr + 12);
    uint64_t part_entry_lba = read_le64(hdr + 72);
    uint32_t num_entries = read_le32(hdr + 80);
    uint32_t entry_size = read_le32(hdr + 84);

    if (header_size < 92u || header_size > 4096u ||
        entry_size < 128u || entry_size > 4096u || part_entry_lba < 2u)
        return 0;

    uint64_t table_off = 0;
    if (!mul_u64(part_entry_lba, sector_size, &table_off) || table_off >= (uint64_t)src->size)
        return 0;

    out->scheme = DEVICE_SCHEME_GPT;
    out->sector_size = sector_size;

    uint32_t scan_count = num_entries > DEVICE_MAX_PARTITIONS
        ? DEVICE_MAX_PARTITIONS : num_entries;
    for (uint32_t i = 0; i < scan_count; ++i) {
        uint64_t rel = 0, entry_off = 0, entry_end = 0;
        if (!mul_u64(i, entry_size, &rel) ||
            !add_u64(table_off, rel, &entry_off) ||
            !add_u64(entry_off, entry_size, &entry_end) ||
            entry_end > (uint64_t)src->size)
            break;

        uint8_t ent[128];
        if (!read_disk_span(src, entry_off, ent, sizeof(ent)))
            break;

        int non_zero_guid = 0;
        for (size_t k = 0; k < 16; ++k) {
            if (ent[k] != 0) {
                non_zero_guid = 1;
                break;
            }
        }
        if (!non_zero_guid)
            continue;

        uint64_t first_lba = read_le64(ent + 32);
        uint64_t last_lba = read_le64(ent + 40);
        uint64_t attrs = read_le64(ent + 48);
        if (!first_lba || last_lba < first_lba)
            continue;

        uint64_t sectors = last_lba - first_lba + 1ULL;
        uint64_t offset = 0, size = 0, end_byte = 0;
        if (!mul_u64(first_lba, sector_size, &offset) ||
            !mul_u64(sectors, sector_size, &size) ||
            !add_u64(offset, size, &end_byte))
            continue;

        devicePartition part = {0};
        part.index = i + 1u;
        part.offset = offset;
        part.size = size;
        part.meta_offset = entry_off;
        part.is_logical = 0;
        part.bootable = (attrs & 0x4ULL) != 0;
        format_gpt_type_guid(ent, part.type_str, sizeof(part.type_str));
        decode_utf16le_ascii(ent + 56, 36u, part.name, sizeof(part.name));
        part.fs_kind = device_fs_detect(src, part.offset, part.size);

        if (!partition_list_push(out, &part)) {
            device_partition_list_free(out);
            errno = ENOMEM;
            return -1;
        }
    }
    return 1;
}

static int is_mbr_extended_type(uint8_t type) {
    return type == 0x05u || type == 0x0Fu || type == 0x85u;
}

static void format_mbr_type(uint8_t type, char *out, size_t out_size) {
    const char *label = NULL;
    switch (type) {
        case 0x01u: label = "FAT12"; break;
        case 0x04u:
        case 0x06u:
        case 0x0Eu: label = "FAT16"; break;
        case 0x05u:
        case 0x0Fu:
        case 0x85u: label = "Extended"; break;
        case 0x07u: label = "NTFS/exFAT"; break;
        case 0x0Bu:
        case 0x0Cu: label = "FAT32"; break;
        case 0x11u: label = "Hidden FAT12"; break;
        case 0x14u:
        case 0x16u:
        case 0x1Eu: label = "Hidden FAT16"; break;
        case 0x17u: label = "Hidden NTFS"; break;
        case 0x1Bu:
        case 0x1Cu: label = "Hidden FAT32"; break;
        case 0x27u: label = "Windows Recovery"; break;
        case 0x82u: label = "Linux swap"; break;
        case 0x83u: label = "Linux"; break;
        case 0x8Eu: label = "Linux LVM"; break;
        case 0xA5u: label = "FreeBSD"; break;
        case 0xA6u: label = "OpenBSD"; break;
        case 0xAFu: label = "Apple HFS+"; break;
        case 0xEEu: label = "GPT Protective"; break;
        case 0xEFu: label = "EFI System"; break;
        case 0xFDu: label = "Linux RAID"; break;
        default: break;
    }
    if (label)
        snprintf(out, out_size, "%s", label);
    else
        snprintf(out, out_size, "MBR 0x%02X", (unsigned int)type);
}

static int scan_ebr_chain(byteSource *src, uint64_t ext_base_lba, uint64_t ext_sectors,
                          unsigned int *next_logical_idx, devicePartitionList *out) {
    uint64_t visited[DEVICE_MAX_EBR_LOGICAL];
    size_t visited_count = 0;
    uint64_t cur_ebr_lba = ext_base_lba;

    while (visited_count < DEVICE_MAX_EBR_LOGICAL) {
        for (size_t i = 0; i < visited_count; ++i) {
            if (visited[i] == cur_ebr_lba)
                return 1; /* Cycle detected: stop cleanly. */
        }
        visited[visited_count++] = cur_ebr_lba;

        uint64_t ebr_off = 0;
        if (!mul_u64(cur_ebr_lba, 512ULL, &ebr_off))
            break;
        uint8_t sector[512];
        if (!read_disk_span(src, ebr_off, sector, sizeof(sector)))
            break;
        if (sector[510] != 0x55u || sector[511] != 0xAAu)
            break;

        const uint8_t *e0 = sector + 0x1BEu;
        uint8_t st0 = e0[0];
        uint8_t ty0 = e0[4];
        uint32_t rel_start0 = read_le32(e0 + 8);
        uint32_t secs0 = read_le32(e0 + 12);
        if ((st0 == 0x00u || st0 == 0x80u) && ty0 != 0u &&
            !is_mbr_extended_type(ty0) && rel_start0 > 0u && secs0 > 0u) {
            uint64_t abs_lba = 0, offset = 0, size = 0, end_byte = 0;
            if (add_u64(cur_ebr_lba, rel_start0, &abs_lba) &&
                mul_u64(abs_lba, 512ULL, &offset) &&
                mul_u64(secs0, 512ULL, &size) &&
                add_u64(offset, size, &end_byte)) {
                devicePartition part = {0};
                part.index = (*next_logical_idx)++;
                part.offset = offset;
                part.size = size;
                part.meta_offset = ebr_off + 0x1BEULL;
                part.is_logical = 1;
                part.bootable = (st0 == 0x80u);
                format_mbr_type(ty0, part.type_str, sizeof(part.type_str));
                part.fs_kind = device_fs_detect(src, part.offset, part.size);
                if (!partition_list_push(out, &part)) {
                    errno = ENOMEM;
                    return 0;
                }
            }
        }

        const uint8_t *e1 = sector + 0x1CEu;
        uint8_t st1 = e1[0];
        uint8_t ty1 = e1[4];
        uint32_t next_rel = read_le32(e1 + 8);
        if ((st1 != 0x00u && st1 != 0x80u) || !is_mbr_extended_type(ty1) ||
            next_rel == 0u || (uint64_t)next_rel >= ext_sectors)
            break;
        if (!add_u64(ext_base_lba, next_rel, &cur_ebr_lba))
            break;
    }
    return 1;
}

static int try_scan_mbr(byteSource *src, devicePartitionList *out) {
    uint8_t mbr[512];
    if (!read_disk_span(src, 0, mbr, sizeof(mbr)))
        return 0;
    if (mbr[510] != 0x55u || mbr[511] != 0xAAu)
        return 0;

    /* Avoid false positives when sector 0 is itself a FAT, NTFS, or exFAT VBR. */
    deviceFsKind vbr_other = DEVICE_FS_NONE;
    if (detect_vbr_other(src, 0, (uint64_t)src->size, &vbr_other) ||
        parse_fat_bpb(src, 0, (uint64_t)src->size, NULL))
        return 0;

    int valid_non_empty = 0;
    for (size_t slot = 0; slot < 4; ++slot) {
        const uint8_t *ent = mbr + 0x1BEu + slot * 16u;
        uint8_t status = ent[0];
        uint8_t type = ent[4];
        uint32_t lba_start = read_le32(ent + 8);
        uint32_t lba_sectors = read_le32(ent + 12);
        if (status != 0x00u && status != 0x80u)
            return 0;
        if (type == 0u)
            continue;
        if (lba_start == 0u || lba_sectors == 0u)
            return 0;
        valid_non_empty++;
    }
    if (!valid_non_empty)
        return 0;

    out->scheme = DEVICE_SCHEME_MBR;
    out->sector_size = 512u;

    unsigned int next_logical = 5u;
    for (size_t slot = 0; slot < 4; ++slot) {
        const uint8_t *ent = mbr + 0x1BEu + slot * 16u;
        uint8_t status = ent[0];
        uint8_t type = ent[4];
        uint32_t lba_start = read_le32(ent + 8);
        uint32_t lba_sectors = read_le32(ent + 12);
        if (type == 0u)
            continue;

        if (is_mbr_extended_type(type)) {
            if (!scan_ebr_chain(src, lba_start, lba_sectors, &next_logical, out)) {
                device_partition_list_free(out);
                return -1;
            }
            continue;
        }

        uint64_t offset = 0, size = 0, end_byte = 0;
        if (!mul_u64(lba_start, 512ULL, &offset) ||
            !mul_u64(lba_sectors, 512ULL, &size) ||
            !add_u64(offset, size, &end_byte))
            continue;

        devicePartition part = {0};
        part.index = (unsigned int)(slot + 1u);
        part.offset = offset;
        part.size = size;
        part.meta_offset = 0x1BEULL + (uint64_t)slot * 16ULL;
        part.is_logical = 0;
        part.bootable = (status == 0x80u);
        format_mbr_type(type, part.type_str, sizeof(part.type_str));
        part.fs_kind = device_fs_detect(src, part.offset, part.size);

        if (!partition_list_push(out, &part)) {
            device_partition_list_free(out);
            errno = ENOMEM;
            return -1;
        }
    }

    if (!out->count) {
        device_partition_list_free(out);
        return 0;
    }
    return 1;
}

int device_scan_partitions(byteSource *src, devicePartitionList *out) {
    if (!src || !out)
        return 0;
    device_partition_list_free(out);

    int gpt = try_scan_gpt_at(src, 512u, out);
    if (gpt < 0)
        return 0;
    if (gpt > 0)
        return 1;

    gpt = try_scan_gpt_at(src, 4096u, out);
    if (gpt < 0)
        return 0;
    if (gpt > 0)
        return 1;

    int mbr = try_scan_mbr(src, out);
    if (mbr < 0)
        return 0;
    return 1;
}

/* --- FAT12 / FAT16 / FAT32 Directory Listing --- */

void device_fs_dir_free(deviceFsDirList *list) {
    if (!list)
        return;
    free(list->items);
    memset(list, 0, sizeof(*list));
}

static int fs_dir_push(deviceFsDirList *list, const deviceFsEntry *entry) {
    if (list->count >= DEVICE_MAX_DIR_ENTRIES)
        return 1;
    if (list->count == list->capacity) {
        size_t next_cap = list->capacity ? list->capacity * 2u : 16u;
        if (next_cap > DEVICE_MAX_DIR_ENTRIES)
            next_cap = DEVICE_MAX_DIR_ENTRIES;
        if (next_cap < list->capacity || next_cap > SIZE_MAX / sizeof(*list->items))
            return 0;
        deviceFsEntry *grown = realloc(list->items, next_cap * sizeof(*grown));
        if (!grown)
            return 0;
        list->items = grown;
        list->capacity = next_cap;
    }
    list->items[list->count++] = *entry;
    return 1;
}

typedef struct vfatLfnState {
    int     active;
    uint8_t checksum;
    uint8_t expected_seq;
    char    buf[261];
} vfatLfnState;

static uint8_t fat_lfn_checksum(const uint8_t short_name[11]) {
    uint8_t sum = 0;
    for (size_t i = 0; i < 11; ++i)
        sum = (uint8_t)(((sum & 1u) ? 0x80u : 0u) + (sum >> 1) + short_name[i]);
    return sum;
}

static void fat_lfn_feed(vfatLfnState *lfn, const uint8_t ent[32]) {
    static const uint8_t char_offs[13] = {
        1u, 3u, 5u, 7u, 9u, 14u, 16u, 18u, 20u, 22u, 24u, 28u, 30u
    };
    uint8_t ord = ent[0];
    uint8_t seq = (uint8_t)(ord & 0x1Fu);
    if (seq < 1u || seq > 20u || ent[12] != 0u) {
        lfn->active = 0;
        return;
    }
    if ((ord & 0x40u) != 0) {
        memset(lfn, 0, sizeof(*lfn));
        lfn->active = 1;
        lfn->checksum = ent[13];
        lfn->expected_seq = (uint8_t)(seq - 1u);
    } else {
        if (!lfn->active || seq != lfn->expected_seq || ent[13] != lfn->checksum) {
            lfn->active = 0;
            return;
        }
        lfn->expected_seq = (uint8_t)(seq - 1u);
    }
    size_t base = (size_t)(seq - 1u) * 13u;
    for (size_t k = 0; k < 13u; ++k) {
        uint16_t ch = read_le16(ent + char_offs[k]);
        if (ch == 0x0000u || ch == 0xFFFFu)
            lfn->buf[base + k] = '\0';
        else if (ch >= 32u && ch < 127u)
            lfn->buf[base + k] = (char)ch;
        else
            lfn->buf[base + k] = '?';
    }
}

static void fat_decode_short_name(const uint8_t ent[32], char *out, size_t out_size) {
    if (!out || out_size < 13u)
        return;
    uint8_t raw[11];
    memcpy(raw, ent, 11);
    if (raw[0] == 0x05u)
        raw[0] = 0xE5u;

    int lower_base = (ent[12] & 0x08u) != 0;
    int lower_ext = (ent[12] & 0x10u) != 0;

    size_t base_len = 8u;
    while (base_len > 0 && raw[base_len - 1u] == ' ')
        base_len--;
    size_t ext_len = 3u;
    while (ext_len > 0 && raw[8u + ext_len - 1u] == ' ')
        ext_len--;

    size_t pos = 0;
    for (size_t i = 0; i < base_len; ++i) {
        unsigned char b = raw[i];
        char c = (b >= 32u && b < 127u) ? (char)b : '?';
        if (lower_base && c >= 'A' && c <= 'Z')
            c = (char)(c + ('a' - 'A'));
        out[pos++] = c;
    }
    if (ext_len > 0) {
        out[pos++] = '.';
        for (size_t i = 0; i < ext_len; ++i) {
            unsigned char b = raw[8u + i];
            char c = (b >= 32u && b < 127u) ? (char)b : '?';
            if (lower_ext && c >= 'A' && c <= 'Z')
                c = (char)(c + ('a' - 'A'));
            out[pos++] = c;
        }
    }
    out[pos] = '\0';
}

/* Returns 1 to continue, 0 when end-of-directory (0x00) is hit, -1 on ENOMEM. */
static int fat_consume_entry(const fatVolume *vol, const uint8_t ent[32],
                             uint64_t abs_meta_off, vfatLfnState *lfn,
                             deviceFsDirList *out) {
    if (ent[0] == 0x00u)
        return 0;
    if (ent[0] == 0xE5u) {
        lfn->active = 0;
        return 1;
    }
    uint8_t attr = ent[11];
    if (attr == 0x0Fu) {
        fat_lfn_feed(lfn, ent);
        return 1;
    }
    if ((attr & 0x08u) != 0) {
        lfn->active = 0;
        return 1;
    }

    char short_name[16] = {0};
    fat_decode_short_name(ent, short_name, sizeof(short_name));
    int has_lfn = lfn->active && lfn->expected_seq == 0u &&
                  lfn->checksum == fat_lfn_checksum(ent) && lfn->buf[0] != '\0';

    if (strcmp(short_name, ".") == 0 || strcmp(short_name, "..") == 0 || !short_name[0]) {
        lfn->active = 0;
        return 1;
    }

    deviceFsEntry item = {0};
    const char *src_name = has_lfn ? lfn->buf : short_name;
    size_t copy_len = strnlen(src_name, sizeof(item.name) - 1u);
    memcpy(item.name, src_name, copy_len);
    item.name[copy_len] = '\0';
    lfn->active = 0;

    item.is_dir = (attr & 0x10u) != 0;
    uint32_t first_cluster = vol->kind == DEVICE_FS_FAT32
        ? (((uint32_t)read_le16(ent + 20) << 16) | (uint32_t)read_le16(ent + 26)) & 0x0FFFFFFFu
        : (uint32_t)read_le16(ent + 26);

    item.size_bytes = item.is_dir ? 0ULL : (uint64_t)read_le32(ent + 28);
    item.meta_offset = abs_meta_off;
    item.data_offset = abs_meta_off;

    if (first_cluster >= 2u && (uint64_t)first_cluster < vol->cluster_count + 2ULL) {
        uint64_t clus_rel = 0, vol_rel = 0, abs_data = 0;
        if (mul_u64((uint64_t)first_cluster - 2ULL, vol->cluster_bytes, &clus_rel) &&
            add_u64(vol->data_offset, clus_rel, &vol_rel) &&
            add_u64(vol->vol_offset, vol_rel, &abs_data)) {
            item.data_offset = abs_data;
        }
        item.dir_id = first_cluster;
    } else {
        item.dir_id = item.is_dir ? UINT64_MAX : 0ULL;
    }

    if (!fs_dir_push(out, &item))
        return -1;
    return out->count >= DEVICE_MAX_DIR_ENTRIES ? 0 : 1;
}

static uint32_t fat_next_cluster(byteSource *src, const fatVolume *vol, uint32_t cluster) {
    if (cluster < 2u || (uint64_t)cluster >= vol->cluster_count + 2ULL)
        return 0;

    uint32_t next = 0;
    if (vol->kind == DEVICE_FS_FAT12) {
        uint64_t off = (uint64_t)cluster + ((uint64_t)cluster / 2ULL);
        uint8_t pair[2];
        if (off + 2ULL > vol->fat_bytes ||
            !read_vol_span(src, vol->vol_offset, vol->vol_size, vol->fat_offset + off, pair, 2))
            return 0;
        uint16_t val = read_le16(pair);
        next = (cluster & 1u) ? (uint32_t)(val >> 4) & 0x0FFFu : (uint32_t)(val & 0x0FFFu);
        if (next < 2u || next >= 0x0FF7u)
            return 0;
    } else if (vol->kind == DEVICE_FS_FAT16) {
        uint64_t off = (uint64_t)cluster * 2ULL;
        uint8_t pair[2];
        if (off + 2ULL > vol->fat_bytes ||
            !read_vol_span(src, vol->vol_offset, vol->vol_size, vol->fat_offset + off, pair, 2))
            return 0;
        next = read_le16(pair);
        if (next < 2u || next >= 0xFFF7u)
            return 0;
    } else {
        uint64_t off = (uint64_t)cluster * 4ULL;
        uint8_t quad[4];
        if (off + 4ULL > vol->fat_bytes ||
            !read_vol_span(src, vol->vol_offset, vol->vol_size, vol->fat_offset + off, quad, 4))
            return 0;
        next = read_le32(quad) & 0x0FFFFFFFu;
        if (next < 2u || next >= 0x0FFFFFF7u)
            return 0;
    }

    if ((uint64_t)next >= vol->cluster_count + 2ULL)
        return 0;
    return next;
}

static int fat_list_dir(byteSource *src, const fatVolume *vol, uint64_t dir_id,
                        deviceFsDirList *out) {
    out->fs_kind = vol->kind;
    out->root_dir_id = vol->kind == DEVICE_FS_FAT32 ? (uint64_t)vol->root_cluster : 0ULL;

    vfatLfnState lfn;
    memset(&lfn, 0, sizeof(lfn));
    uint8_t chunk[512];

    if ((vol->kind == DEVICE_FS_FAT12 || vol->kind == DEVICE_FS_FAT16) && dir_id == 0ULL) {
        uint64_t done = 0;
        while (done + 32ULL <= vol->root_dir_bytes) {
            uint64_t left = vol->root_dir_bytes - done;
            size_t step = left < sizeof(chunk) ? (size_t)left : sizeof(chunk);
            step -= step % 32u;
            if (!step)
                break;
            if (!read_vol_span(src, vol->vol_offset, vol->vol_size,
                               vol->root_dir_offset + done, chunk, step))
                return out->count > 0 ? 1 : 0;
            for (size_t off = 0; off < step; off += 32u) {
                uint64_t abs_meta = vol->vol_offset + vol->root_dir_offset + done + off;
                int rc = fat_consume_entry(vol, chunk + off, abs_meta, &lfn, out);
                if (rc < 0) {
                    errno = ENOMEM;
                    return 0;
                }
                if (rc == 0)
                    return 1;
            }
            done += step;
        }
        return 1;
    }

    uint64_t start_id = (dir_id == 0ULL && vol->kind == DEVICE_FS_FAT32)
        ? (uint64_t)vol->root_cluster : dir_id;
    if (start_id < 2ULL || start_id >= vol->cluster_count + 2ULL || start_id > UINT32_MAX)
        return 0;

    uint32_t *visited = malloc(DEVICE_MAX_CHAIN_STEPS * sizeof(*visited));
    if (!visited) {
        errno = ENOMEM;
        return 0;
    }

    uint32_t cur = (uint32_t)start_id;
    size_t hops = 0;
    while (cur >= 2u && hops < DEVICE_MAX_CHAIN_STEPS) {
        for (size_t i = 0; i < hops; ++i) {
            if (visited[i] == cur) {
                free(visited);
                return 1; /* Cyclic FAT chain terminated cleanly. */
            }
        }
        visited[hops++] = cur;

        uint64_t clus_rel = 0, dir_rel = 0;
        if (!mul_u64((uint64_t)cur - 2ULL, vol->cluster_bytes, &clus_rel) ||
            !add_u64(vol->data_offset, clus_rel, &dir_rel))
            break;

        uint64_t done = 0;
        while (done + 32ULL <= vol->cluster_bytes) {
            uint64_t left = vol->cluster_bytes - done;
            size_t step = left < sizeof(chunk) ? (size_t)left : sizeof(chunk);
            step -= step % 32u;
            if (!step)
                break;
            if (!read_vol_span(src, vol->vol_offset, vol->vol_size,
                               dir_rel + done, chunk, step)) {
                free(visited);
                return hops > 1u || out->count > 0 ? 1 : 0;
            }
            for (size_t off = 0; off < step; off += 32u) {
                uint64_t abs_meta = vol->vol_offset + dir_rel + done + off;
                int rc = fat_consume_entry(vol, chunk + off, abs_meta, &lfn, out);
                if (rc < 0) {
                    free(visited);
                    errno = ENOMEM;
                    return 0;
                }
                if (rc == 0) {
                    free(visited);
                    return 1;
                }
            }
            done += step;
        }
        cur = fat_next_cluster(src, vol, cur);
    }

    free(visited);
    return 1;
}

/* --- ext2 / ext3 / ext4 Inode, Extent Tree, and Directory Listing --- */

typedef struct extInode {
    uint16_t mode;
    uint32_t flags;
    uint64_t size;
    uint64_t meta_offset;
    uint8_t  i_block[60];
} extInode;

static int ext_read_inode(byteSource *src, const extVolume *vol, uint64_t ino,
                          extInode *out) {
    if (ino < 2ULL || ino > vol->inodes_count)
        return 0;

    uint64_t group = (ino - 1ULL) / vol->inodes_per_group;
    uint64_t idx = (ino - 1ULL) % vol->inodes_per_group;

    uint64_t gdt_base = 0, gd_off = 0, desc_rel = 0;
    if (!mul_u64(vol->gdt_block, vol->block_size, &gdt_base) ||
        !mul_u64(group, vol->desc_size, &gd_off) ||
        !add_u64(gdt_base, gd_off, &desc_rel))
        return 0;

    uint8_t gd[64];
    size_t gd_read = vol->desc_size >= 64u ? 64u : 32u;
    if (!read_vol_span(src, vol->vol_offset, vol->vol_size, desc_rel, gd, gd_read))
        return 0;

    uint64_t inode_table_blk = read_le32(gd + 8);
    if (vol->desc_size >= 64u && (vol->feature_incompat & 0x0080u) != 0)
        inode_table_blk |= (uint64_t)read_le32(gd + 40) << 32;
    if (!inode_table_blk || inode_table_blk >= vol->blocks_count)
        return 0;

    uint64_t tbl_off = 0, ino_off = 0, ino_rel = 0, abs_meta = 0;
    if (!mul_u64(inode_table_blk, vol->block_size, &tbl_off) ||
        !mul_u64(idx, vol->inode_size, &ino_off) ||
        !add_u64(tbl_off, ino_off, &ino_rel) ||
        !add_u64(vol->vol_offset, ino_rel, &abs_meta))
        return 0;

    uint8_t raw[128];
    if (!read_vol_span(src, vol->vol_offset, vol->vol_size, ino_rel, raw, sizeof(raw)))
        return 0;

    uint16_t mode = read_le16(raw + 0);
    uint64_t size = read_le32(raw + 4);
    if (vol->rev_level >= 1u &&
        ((mode & 0xF000u) == 0x8000u ||
         ((mode & 0xF000u) == 0x4000u && (vol->feature_incompat & 0x4000u) != 0))) {
        size |= (uint64_t)read_le32(raw + 108) << 32;
    }

    out->mode = mode;
    out->flags = read_le32(raw + 32);
    out->size = size;
    out->meta_offset = abs_meta;
    memcpy(out->i_block, raw + 40, sizeof(out->i_block));
    return 1;
}

static int ext_resolve_extent_block(byteSource *src, const extVolume *vol,
                                    const extInode *inode, uint32_t lblock,
                                    int for_dir_read, uint64_t *phys_out) {
    *phys_out = 0;
    uint8_t *node_buf = NULL;
    const uint8_t *node = inode->i_block;
    size_t node_bytes = sizeof(inode->i_block);
    uint16_t max_depth = EXT_MAX_EXTENT_DEPTH;

    for (unsigned step = 0; step <= EXT_MAX_EXTENT_DEPTH; ++step) {
        if (node_bytes < 12u)
            break;
        uint16_t magic = read_le16(node + 0);
        uint16_t entries = read_le16(node + 2);
        uint16_t max_ent = read_le16(node + 4);
        uint16_t depth = read_le16(node + 6);
        size_t cap_entries = (node_bytes - 12u) / 12u;

        if (magic != EXT4_EXTENT_MAGIC || entries > max_ent ||
            entries > cap_entries || depth > max_depth) {
            free(node_buf);
            return 0;
        }

        if (depth == 0u) {
            for (uint16_t i = 0; i < entries; ++i) {
                const uint8_t *ex = node + 12u + (size_t)i * 12u;
                uint32_t ee_block = read_le32(ex + 0);
                uint16_t raw_len = read_le16(ex + 4);
                int unwritten = raw_len > 32768u;
                uint32_t ee_len = unwritten ? (uint32_t)(raw_len - 32768u) : (uint32_t)raw_len;
                if (!ee_len)
                    continue;
                uint64_t ee_start = (uint64_t)read_le32(ex + 8) |
                                    ((uint64_t)read_le16(ex + 6) << 32);
                if (lblock >= ee_block && (uint64_t)lblock - ee_block < ee_len) {
                    if (for_dir_read && unwritten) {
                        *phys_out = 0;
                        free(node_buf);
                        return 1;
                    }
                    uint64_t target = ee_start + ((uint64_t)lblock - ee_block);
                    free(node_buf);
                    if (!target || target >= vol->blocks_count)
                        return 0;
                    *phys_out = target;
                    return 1;
                }
            }
            free(node_buf);
            *phys_out = 0;
            return 1;
        }

        /* Internal extent index node: find last index entry with ei_block <= lblock. */
        if (entries == 0u) {
            free(node_buf);
            *phys_out = 0;
            return 1;
        }
        int chosen = -1;
        for (uint16_t i = 0; i < entries; ++i) {
            const uint8_t *ix = node + 12u + (size_t)i * 12u;
            uint32_t ei_block = read_le32(ix + 0);
            if (ei_block <= lblock)
                chosen = (int)i;
            else
                break;
        }
        if (chosen < 0) {
            free(node_buf);
            *phys_out = 0;
            return 1;
        }
        const uint8_t *ix = node + 12u + (size_t)chosen * 12u;
        uint64_t child_blk = (uint64_t)read_le32(ix + 4) |
                             ((uint64_t)read_le16(ix + 8) << 32);
        if (!child_blk || child_blk >= vol->blocks_count) {
            free(node_buf);
            return 0;
        }
        uint64_t child_rel = 0;
        if (!mul_u64(child_blk, vol->block_size, &child_rel)) {
            free(node_buf);
            return 0;
        }
        if (!node_buf) {
            node_buf = malloc(vol->block_size);
            if (!node_buf) {
                errno = ENOMEM;
                return 0;
            }
        }
        if (!read_vol_span(src, vol->vol_offset, vol->vol_size,
                           child_rel, node_buf, vol->block_size)) {
            free(node_buf);
            return 0;
        }
        node = node_buf;
        node_bytes = vol->block_size;
        max_depth = (uint16_t)(depth - 1u);
    }

    free(node_buf);
    return 0;
}

static int ext_resolve_block(byteSource *src, const extVolume *vol, const extInode *inode,
                             uint32_t lblock, int for_dir_read, uint64_t *phys_out) {
    *phys_out = 0;
    if ((inode->flags & EXT4_INLINE_DATA_FL) != 0)
        return 1;
    if ((inode->flags & EXT4_EXTENTS_FL) != 0)
        return ext_resolve_extent_block(src, vol, inode, lblock, for_dir_read, phys_out);

    /* Classic direct (0..11), single-indirect (12), and double-indirect (13) block map. */
    if (lblock < 12u) {
        uint64_t blk = read_le32(inode->i_block + (size_t)lblock * 4u);
        if (blk >= vol->blocks_count)
            return 0;
        *phys_out = blk;
        return 1;
    }

    uint32_t ptrs = vol->block_size / 4u;
    uint32_t rem = lblock - 12u;
    if (rem < ptrs) {
        uint64_t ind = read_le32(inode->i_block + 12u * 4u);
        if (!ind)
            return 1;
        if (ind >= vol->blocks_count)
            return 0;
        uint64_t ind_off = 0;
        uint8_t quad[4];
        if (!mul_u64(ind, vol->block_size, &ind_off) ||
            !read_vol_span(src, vol->vol_offset, vol->vol_size,
                           ind_off + (uint64_t)rem * 4ULL, quad, 4))
            return 0;
        uint64_t blk = read_le32(quad);
        if (blk >= vol->blocks_count)
            return 0;
        *phys_out = blk;
        return 1;
    }

    rem -= ptrs;
    uint64_t dind_cap = (uint64_t)ptrs * (uint64_t)ptrs;
    if ((uint64_t)rem < dind_cap) {
        uint64_t dind = read_le32(inode->i_block + 13u * 4u);
        if (!dind)
            return 1;
        if (dind >= vol->blocks_count)
            return 0;
        uint32_t outer = rem / ptrs;
        uint32_t inner = rem % ptrs;
        uint64_t dind_off = 0, ind_off = 0;
        uint8_t quad[4];
        if (!mul_u64(dind, vol->block_size, &dind_off) ||
            !read_vol_span(src, vol->vol_offset, vol->vol_size,
                           dind_off + (uint64_t)outer * 4ULL, quad, 4))
            return 0;
        uint64_t ind = read_le32(quad);
        if (!ind)
            return 1;
        if (ind >= vol->blocks_count ||
            !mul_u64(ind, vol->block_size, &ind_off) ||
            !read_vol_span(src, vol->vol_offset, vol->vol_size,
                           ind_off + (uint64_t)inner * 4ULL, quad, 4))
            return 0;
        uint64_t blk = read_le32(quad);
        if (blk >= vol->blocks_count)
            return 0;
        *phys_out = blk;
        return 1;
    }
    return 0;
}

static int ext_list_dir(byteSource *src, const extVolume *vol, uint64_t dir_id,
                        deviceFsDirList *out) {
    out->fs_kind = vol->kind;
    out->root_dir_id = 2ULL;

    uint64_t target_ino = dir_id == 0ULL ? 2ULL : dir_id;
    extInode dir_inode;
    if (!ext_read_inode(src, vol, target_ino, &dir_inode))
        return 0;
    if ((dir_inode.mode & 0xF000u) != 0x4000u)
        return 0;

    uint64_t total_blocks = (dir_inode.size + (uint64_t)vol->block_size - 1ULL) / vol->block_size;
    if (total_blocks > DEVICE_MAX_DIR_BLOCKS)
        total_blocks = DEVICE_MAX_DIR_BLOCKS;

    uint8_t *blk = malloc(vol->block_size);
    if (!blk) {
        errno = ENOMEM;
        return 0;
    }

    int has_filetype = (vol->feature_incompat & 0x0002u) != 0;

    for (uint64_t lb = 0; lb < total_blocks && out->count < DEVICE_MAX_DIR_ENTRIES; ++lb) {
        uint64_t phys = 0;
        if (!ext_resolve_block(src, vol, &dir_inode, (uint32_t)lb, 1, &phys))
            break;
        if (!phys)
            continue;

        uint64_t blk_rel = 0;
        if (!mul_u64(phys, vol->block_size, &blk_rel))
            break;

        uint64_t byte_pos = lb * (uint64_t)vol->block_size;
        uint64_t rem_size = dir_inode.size > byte_pos ? dir_inode.size - byte_pos : 0ULL;
        size_t limit = rem_size < vol->block_size ? (size_t)rem_size : (size_t)vol->block_size;
        if (limit < 8u)
            break;
        if (!read_vol_span(src, vol->vol_offset, vol->vol_size, blk_rel, blk, limit))
            break;

        size_t pos = 0;
        while (pos + 8u <= limit && out->count < DEVICE_MAX_DIR_ENTRIES) {
            uint32_t entry_ino = read_le32(blk + pos + 0);
            uint16_t rec_len = read_le16(blk + pos + 4);
            if (rec_len < 8u || (rec_len & 3u) != 0 || pos + rec_len > limit)
                break;

            uint8_t name_len = blk[pos + 6];
            uint8_t file_type = has_filetype ? blk[pos + 7] : 0u;
            if (entry_ino != 0u && name_len > 0u && 8u + (size_t)name_len <= (size_t)rec_len) {
                const uint8_t *raw_name = blk + pos + 8u;
                int is_dot = (name_len == 1u && raw_name[0] == '.') ||
                             (name_len == 2u && raw_name[0] == '.' && raw_name[1] == '.');
                if (!is_dot) {
                    deviceFsEntry item = {0};
                    size_t copy_len = name_len < sizeof(item.name) - 1u
                        ? (size_t)name_len : sizeof(item.name) - 1u;
                    for (size_t k = 0; k < copy_len; ++k) {
                        unsigned char b = raw_name[k];
                        item.name[k] = (b >= 32u && b < 127u) ? (char)b : '?';
                    }
                    item.name[copy_len] = '\0';

                    extInode child;
                    if (ext_read_inode(src, vol, entry_ino, &child)) {
                        item.is_dir = (file_type == 2u) || ((child.mode & 0xF000u) == 0x4000u);
                        item.size_bytes = item.is_dir ? 0ULL : child.size;
                        item.meta_offset = child.meta_offset;
                        item.data_offset = child.meta_offset;
                        item.dir_id = entry_ino;

                        int is_fast_symlink = (child.mode & 0xF000u) == 0xA000u &&
                                              child.size < 60ULL &&
                                              (child.flags & EXT4_EXTENTS_FL) == 0;
                        if ((child.size > 0ULL || item.is_dir) &&
                            (child.flags & EXT4_INLINE_DATA_FL) == 0 && !is_fast_symlink) {
                            uint64_t first_phys = 0, data_rel = 0, abs_data = 0;
                            if (ext_resolve_block(src, vol, &child, 0u, 0, &first_phys) &&
                                first_phys > 0ULL &&
                                mul_u64(first_phys, vol->block_size, &data_rel) &&
                                add_u64(vol->vol_offset, data_rel, &abs_data)) {
                                item.data_offset = abs_data;
                            }
                        }
                    } else {
                        item.is_dir = (file_type == 2u);
                        item.meta_offset = vol->vol_offset + blk_rel + pos;
                        item.data_offset = item.meta_offset;
                        item.dir_id = item.is_dir ? UINT64_MAX : entry_ino;
                    }

                    if (!fs_dir_push(out, &item)) {
                        free(blk);
                        errno = ENOMEM;
                        return 0;
                    }
                }
            }
            pos += rec_len;
        }
    }

    free(blk);
    return 1;
}

int device_fs_list_dir(byteSource *src, uint64_t vol_offset, uint64_t vol_size,
                       uint64_t dir_id, deviceFsDirList *out) {
    if (!src || !out || !vol_size || dir_id == UINT64_MAX)
        return 0;
    device_fs_dir_free(out);

    fatVolume fat;
    if (parse_fat_bpb(src, vol_offset, vol_size, &fat)) {
        if (!fat_list_dir(src, &fat, dir_id, out)) {
            device_fs_dir_free(out);
            return 0;
        }
        return 1;
    }

    extVolume ext;
    if (parse_ext_superblock(src, vol_offset, vol_size, &ext)) {
        if (!ext_list_dir(src, &ext, dir_id, out)) {
            device_fs_dir_free(out);
            return 0;
        }
        return 1;
    }

    return 0;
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

/* --- Interactive Alt-F3 Device & Volume Browser Menu --- */

static void reset_volume_browser_state(void) {
    device_partition_list_free(&menu_parts);
    device_fs_dir_free(&menu_dir);
    menu_part_choice = 0;
    menu_vol_in_fs = 0;
    menu_vol_raw_fs = 0;
    menu_vol_active_part = 0;
    menu_vol_offset = 0;
    menu_vol_size = 0;
    menu_vol_fs_kind = DEVICE_FS_NONE;
    menu_dir_depth = 0;
}

static void cleanup_menu_state(void) {
    device_list_free(&menu_devices);
    reset_volume_browser_state();
}

static void register_menu_cleanup(void) {
    if (!menu_atexit_registered) {
        atexit(cleanup_menu_state);
        menu_atexit_registered = 1;
    }
}

static size_t find_current_device_choice(void) {
    if (!global_cfg.filename)
        return 0;
    for (size_t i = 0; i < menu_devices.count; ++i) {
        if (strcmp(menu_devices.items[i].path, global_cfg.filename) == 0)
            return i;
    }
    return 0;
}

static int probe_open_volume(void) {
    reset_volume_browser_state();
    if (!global_cfg.fp || !global_cfg.num_bytes)
        return 0;

    byteSource src = file_source_optional();
    if (device_scan_partitions(&src, &menu_parts) &&
        menu_parts.scheme != DEVICE_SCHEME_NONE && menu_parts.count > 0) {
        return 1;
    }

    deviceFsKind fs = device_fs_detect(&src, 0, (uint64_t)src.size);
    if (device_fs_is_browsable(fs) &&
        device_fs_list_dir(&src, 0, (uint64_t)src.size, 0, &menu_dir)) {
        menu_vol_in_fs = 1;
        menu_vol_raw_fs = 1;
        menu_vol_offset = 0;
        menu_vol_size = (uint64_t)src.size;
        menu_vol_fs_kind = fs;
        menu_dir_stack[0].dir_id = menu_dir.root_dir_id;
        menu_dir_stack[0].saved_choice = 0;
        menu_dir_stack[0].name[0] = '\0';
        menu_dir_depth = 1;
        return 1;
    }
    return 0;
}

static size_t current_volume_count(void) {
    return menu_vol_in_fs ? menu_dir.count : menu_parts.count;
}

void device_menu_open(void) {
    register_menu_cleanup();
    (void)device_enumerate(&menu_devices);
    menu_devices_choice = find_current_device_choice();
    int has_vol = probe_open_volume();
    menu_tab = has_vol ? MENU_TAB_VOLUME : MENU_TAB_DEVICES;
    global_cfg.device_choice = has_vol ? 0 : menu_devices_choice;
    global_cfg.device_menu = 1;
    global_cfg.statusmsg[0] = '\0';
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
    (void)probe_open_volume();
    menu_devices_choice = find_current_device_choice();
    menu_tab = MENU_TAB_DEVICES;
    global_cfg.device_choice = menu_devices_choice;
    global_cfg.device_menu = 1;
    global_cfg.statusmsg[0] = '\0';
}

void device_menu_close(void) {
    global_cfg.device_menu = 0;
    menu_tab = MENU_TAB_DEVICES;
    menu_devices_choice = 0;
    device_list_free(&menu_devices);
    reset_volume_browser_state();
}

static int jump_from_browser(uint64_t target_u64, int force_hex, size_t *landed_out) {
    if (target_u64 > (uint64_t)SIZE_MAX || target_u64 > (uint64_t)global_cfg.num_bytes) {
        editor_set_status_message("Offset 0x%" PRIx64 " is outside open file (%zu bytes)",
                                  target_u64, global_cfg.num_bytes);
        return 0;
    }
    size_t target = (size_t)target_u64;
    if (target == global_cfg.num_bytes && target > 0)
        target--;
    if (target != global_cfg.cur_byte)
        addressing_jump_push(global_cfg.cur_byte);
    global_cfg.cur_byte = target;
    if (force_hex)
        global_cfg.mode = HEX_MODE;
    device_menu_close();
    switch_mode();
    if (landed_out)
        *landed_out = target;
    return 1;
}

static void jump_to_partition_offset(const devicePartition *part) {
    char label[128];
    if (part->name[0])
        snprintf(label, sizeof(label), "#%u (%s)", part->index, part->name);
    else
        snprintf(label, sizeof(label), "#%u (%s)", part->index, part->type_str);
    size_t landed = 0;
    if (jump_from_browser(part->offset, 0, &landed))
        editor_set_status_message("Partition %s at 0x%zx", label, landed);
}

static void toggle_menu_tab(void) {
    if (menu_tab == MENU_TAB_DEVICES) {
        menu_devices_choice = global_cfg.device_choice;
        menu_tab = MENU_TAB_VOLUME;
        size_t saved = menu_vol_in_fs && menu_dir_depth
            ? menu_dir_stack[menu_dir_depth - 1].saved_choice : menu_part_choice;
        size_t count = current_volume_count();
        global_cfg.device_choice = (count && saved >= count) ? count - 1 : (count ? saved : 0);
    } else {
        if (menu_vol_in_fs && menu_dir_depth)
            menu_dir_stack[menu_dir_depth - 1].saved_choice = global_cfg.device_choice;
        else
            menu_part_choice = global_cfg.device_choice;
        menu_tab = MENU_TAB_DEVICES;
        size_t count = menu_devices.count;
        global_cfg.device_choice = (count && menu_devices_choice >= count)
            ? count - 1 : (count ? menu_devices_choice : 0);
    }
    global_cfg.statusmsg[0] = '\0';
}

static void volume_browser_keypress(int key) {
    if (key == 127 || key == '\b' || key == CTRL_KEY('h')) {
        if (!menu_vol_in_fs) {
            editor_set_status_message("Already at top level");
            return;
        }
        if (menu_dir_depth > 1u) {
            uint64_t parent_id = menu_dir_stack[menu_dir_depth - 2u].dir_id;
            size_t restored = menu_dir_stack[menu_dir_depth - 2u].saved_choice;
            byteSource src = file_source();
            deviceFsDirList parent_dir = {0};
            if (!device_fs_list_dir(&src, menu_vol_offset, menu_vol_size, parent_id, &parent_dir)) {
                editor_set_status_message("Cannot read parent directory");
                return;
            }
            device_fs_dir_free(&menu_dir);
            menu_dir = parent_dir;
            menu_dir_depth--;
            global_cfg.device_choice = (menu_dir.count && restored >= menu_dir.count)
                ? menu_dir.count - 1u : (menu_dir.count ? restored : 0u);
            global_cfg.statusmsg[0] = '\0';
            return;
        }
        if (!menu_vol_raw_fs && menu_parts.count > 0) {
            device_fs_dir_free(&menu_dir);
            menu_vol_in_fs = 0;
            menu_dir_depth = 0;
            global_cfg.device_choice = menu_vol_active_part < menu_parts.count
                ? menu_vol_active_part : 0u;
            global_cfg.statusmsg[0] = '\0';
            return;
        }
        editor_set_status_message("Already at root directory");
        return;
    }

    if (!menu_vol_in_fs) {
        if (!menu_parts.count || global_cfg.device_choice >= menu_parts.count) {
            if (key == '\r' || key == '\n' || key == ' ' || key == 'g' || key == F5_KEY)
                editor_set_status_message("No partition selected");
            return;
        }
        const devicePartition *part = &menu_parts.items[global_cfg.device_choice];
        if (key == ' ' || key == 'g') {
            jump_to_partition_offset(part);
            return;
        }
        if (key == F5_KEY) {
            unsigned int p_idx = part->index;
            size_t landed = 0;
            if (jump_from_browser(part->meta_offset, 1, &landed))
                editor_set_status_message("Partition #%u table entry at 0x%zx", p_idx, landed);
            return;
        }
        if (key == '\r' || key == '\n') {
            if (device_fs_is_browsable(part->fs_kind)) {
                byteSource src = file_source();
                deviceFsDirList root_dir = {0};
                if (!device_fs_list_dir(&src, part->offset, part->size, 0, &root_dir)) {
                    editor_set_status_message("Cannot read %s root directory",
                                              device_fs_kind_name(part->fs_kind));
                    return;
                }
                menu_part_choice = global_cfg.device_choice;
                menu_vol_active_part = global_cfg.device_choice;
                menu_vol_offset = part->offset;
                menu_vol_size = part->size;
                menu_vol_fs_kind = part->fs_kind;
                menu_vol_in_fs = 1;
                menu_vol_raw_fs = 0;
                device_fs_dir_free(&menu_dir);
                menu_dir = root_dir;
                menu_dir_stack[0].dir_id = root_dir.root_dir_id;
                menu_dir_stack[0].saved_choice = 0;
                menu_dir_stack[0].name[0] = '\0';
                menu_dir_depth = 1;
                global_cfg.device_choice = 0;
                global_cfg.statusmsg[0] = '\0';
                return;
            }
            jump_to_partition_offset(part);
            return;
        }
        size_t prev = global_cfg.device_choice;
        global_cfg.device_choice = editor_menu_choice(global_cfg.device_choice,
                                                      menu_parts.count, key);
        if (global_cfg.device_choice != prev)
            global_cfg.statusmsg[0] = '\0';
        return;
    }

    /* Inside a filesystem directory. */
    if (key == 'g' || key == F5_KEY) {
        if (!menu_dir.count || global_cfg.device_choice >= menu_dir.count) {
            editor_set_status_message("Empty directory");
            return;
        }
        const deviceFsEntry *entry = &menu_dir.items[global_cfg.device_choice];
        char name_copy[DEVICE_FS_NAME_MAX];
        snprintf(name_copy, sizeof(name_copy), "%s", entry->name);
        size_t landed = 0;
        if (jump_from_browser(entry->meta_offset, 1, &landed))
            editor_set_status_message("Metadata for %s at 0x%zx", name_copy, landed);
        return;
    }

    if (key == '\r' || key == '\n') {
        if (!menu_dir.count || global_cfg.device_choice >= menu_dir.count) {
            editor_set_status_message("Empty directory");
            return;
        }
        const deviceFsEntry *entry = &menu_dir.items[global_cfg.device_choice];
        if (entry->is_dir) {
            if (menu_dir_depth >= DEVICE_DIR_STACK_MAX) {
                editor_set_status_message("Directory depth limit (%u) reached",
                                          DEVICE_DIR_STACK_MAX);
                return;
            }
            if (entry->dir_id == UINT64_MAX) {
                editor_set_status_message("Invalid directory reference");
                return;
            }
            char child_name[DEVICE_FS_NAME_MAX];
            uint64_t child_id = entry->dir_id;
            snprintf(child_name, sizeof(child_name), "%s", entry->name);

            byteSource src = file_source();
            deviceFsDirList child_dir = {0};
            if (!device_fs_list_dir(&src, menu_vol_offset, menu_vol_size, child_id, &child_dir)) {
                editor_set_status_message("Cannot read directory %s", child_name);
                return;
            }
            menu_dir_stack[menu_dir_depth - 1u].saved_choice = global_cfg.device_choice;
            menu_dir_stack[menu_dir_depth].dir_id = child_id;
            menu_dir_stack[menu_dir_depth].saved_choice = 0;
            memcpy(menu_dir_stack[menu_dir_depth].name, child_name, sizeof(child_name));
            menu_dir_depth++;
            device_fs_dir_free(&menu_dir);
            menu_dir = child_dir;
            global_cfg.device_choice = 0;
            global_cfg.statusmsg[0] = '\0';
            return;
        }

        char name_copy[DEVICE_FS_NAME_MAX];
        char size_str[DEVICE_SIZE_STR_MAX];
        snprintf(name_copy, sizeof(name_copy), "%s", entry->name);
        device_format_size(entry->size_bytes, size_str, sizeof(size_str));
        uint64_t target = entry->data_offset;
        if (!entry->size_bytes || target > (uint64_t)SIZE_MAX ||
            target > (uint64_t)global_cfg.num_bytes)
            target = entry->meta_offset;
        size_t landed = 0;
        if (jump_from_browser(target, 0, &landed))
            editor_set_status_message("File %s (%s) at 0x%zx", name_copy, size_str, landed);
        return;
    }

    size_t prev = global_cfg.device_choice;
    global_cfg.device_choice = editor_menu_choice(global_cfg.device_choice,
                                                  menu_dir.count, key);
    if (global_cfg.device_choice != prev)
        global_cfg.statusmsg[0] = '\0';
}

void device_menu_keypress(int key) {
    if (key == '\x1b' || key == ALT_F3) {
        device_menu_close();
        return;
    }
    if (key == '\t' || key == SHIFT_TAB) {
        toggle_menu_tab();
        return;
    }
    if (menu_tab == MENU_TAB_VOLUME) {
        volume_browser_keypress(key);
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

static void format_dir_breadcrumb(char *out, size_t out_size) {
    if (!out || !out_size)
        return;
    if (menu_dir_depth <= 1u) {
        snprintf(out, out_size, "/");
        return;
    }
    size_t pos = 0;
    for (size_t i = 1; i < menu_dir_depth && pos + 1 < out_size; ++i) {
        int n = snprintf(out + pos, out_size - pos, "/%s", menu_dir_stack[i].name);
        if (n < 0)
            break;
        size_t added = (size_t)n;
        if (added >= out_size - pos) {
            pos = out_size - 1;
            break;
        }
        pos += added;
    }
    out[pos] = '\0';
}

static void draw_volume_browser(append_buffer *ab) {
    size_t visible = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;

    if (!menu_vol_in_fs) {
        size_t count = menu_parts.count;
        size_t choice = global_cfg.device_choice;
        if (count && choice >= count)
            choice = count - 1;
        size_t first = choice / visible * visible;
        const char *scheme = menu_parts.scheme == DEVICE_SCHEME_GPT ? "GPT"
                           : menu_parts.scheme == DEVICE_SCHEME_MBR ? "MBR" : "None";

        for (size_t y = 0; y < global_cfg.screenrows; ++y) {
            append_to_buffer(ab, "\x1b[K", 3);
            if (!y) {
                char title[192];
                if (!count) {
                    snprintf(title, sizeof(title),
                             global_cfg.screencols >= 52
                                 ? "Partitions 0 | No partition table [Tab: Devices]"
                                 : "Partitions 0");
                } else if (global_cfg.screencols >= 56) {
                    snprintf(title, sizeof(title),
                             "Partitions %zu/%zu (%s) | Enter browse/go [Tab: Devices]",
                             choice + 1, count, scheme);
                } else {
                    snprintf(title, sizeof(title), "Partitions %zu/%zu (%s)",
                             choice + 1, count, scheme);
                }
                append_sanitized(ab, title, global_cfg.screencols);
            } else if (!count && y == 1) {
                append_sanitized(ab, "  No MBR/GPT partitions or FAT/ext filesystem found",
                                 global_cfg.screencols);
            } else if (first + y - 1 < count) {
                size_t idx = first + y - 1;
                const devicePartition *part = &menu_parts.items[idx];
                char size_str[DEVICE_SIZE_STR_MAX];
                device_format_size(part->size, size_str, sizeof(size_str));
                const char *fs_str = device_fs_kind_name(part->fs_kind);
                char line[320];
                if (global_cfg.screencols >= 64) {
                    snprintf(line, sizeof(line),
                             "%c #%-2u 0x%010" PRIx64 " %10s  %-18.18s %-6s %s",
                             idx == choice ? '>' : ' ', part->index, part->offset,
                             size_str, part->type_str, fs_str, part->name);
                } else if (global_cfg.screencols >= 40) {
                    snprintf(line, sizeof(line), "%c #%-2u 0x%08" PRIx64 " %9s %-6s %s",
                             idx == choice ? '>' : ' ', part->index, part->offset,
                             size_str, fs_str,
                             part->name[0] ? part->name : part->type_str);
                } else {
                    snprintf(line, sizeof(line), "%c #%u %s %s",
                             idx == choice ? '>' : ' ', part->index, size_str, fs_str);
                }
                if (idx == choice)
                    append_to_buffer(ab, "\x1b[7m", 4);
                append_sanitized(ab, line, global_cfg.screencols);
                if (idx == choice)
                    append_to_buffer(ab, "\x1b[m", 3);
            }
            append_to_buffer(ab, "\r\n", 2);
        }
        return;
    }

    size_t count = menu_dir.count;
    size_t choice = global_cfg.device_choice;
    if (count && choice >= count)
        choice = count - 1;
    size_t first = choice / visible * visible;

    char path_buf[256];
    format_dir_breadcrumb(path_buf, sizeof(path_buf));
    char scope[320];
    if (!menu_vol_raw_fs && menu_vol_active_part < menu_parts.count) {
        snprintf(scope, sizeof(scope), "#%u %s %s",
                 menu_parts.items[menu_vol_active_part].index,
                 device_fs_kind_name(menu_vol_fs_kind), path_buf);
    } else {
        snprintf(scope, sizeof(scope), "%s %s",
                 device_fs_kind_name(menu_vol_fs_kind), path_buf);
    }

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            char title[448];
            if (!count) {
                snprintf(title, sizeof(title), "Files 0 | %s", scope);
            } else if (global_cfg.screencols >= 52) {
                snprintf(title, sizeof(title), "Files %zu/%zu | %s",
                         choice + 1, count, scope);
            } else {
                snprintf(title, sizeof(title), "Files %zu/%zu %s",
                         choice + 1, count, path_buf);
            }
            append_sanitized(ab, title, global_cfg.screencols);
        } else if (!count && y == 1) {
            append_sanitized(ab, "  (empty directory)", global_cfg.screencols);
        } else if (first + y - 1 < count) {
            size_t idx = first + y - 1;
            const deviceFsEntry *entry = &menu_dir.items[idx];
            char size_str[DEVICE_SIZE_STR_MAX];
            const char *kind_or_size = "[DIR]";
            if (!entry->is_dir) {
                device_format_size(entry->size_bytes, size_str, sizeof(size_str));
                kind_or_size = size_str;
            }
            char line[320];
            if (global_cfg.screencols >= 52) {
                snprintf(line, sizeof(line), "%c %10s  0x%010" PRIx64 "  %s%s",
                         idx == choice ? '>' : ' ', kind_or_size,
                         entry->data_offset, entry->name, entry->is_dir ? "/" : "");
            } else {
                snprintf(line, sizeof(line), "%c %9s %s%s",
                         idx == choice ? '>' : ' ', kind_or_size,
                         entry->name, entry->is_dir ? "/" : "");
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

void device_menu_draw(append_buffer *ab) {
    if (menu_tab == MENU_TAB_VOLUME) {
        draw_volume_browser(ab);
        return;
    }

    size_t count = menu_devices.count;
    size_t visible = global_cfg.screenrows > 1 ? global_cfg.screenrows - 1 : 1;
    size_t choice = global_cfg.device_choice;
    if (count && choice >= count)
        choice = count - 1;
    size_t first = choice / visible * visible;

    for (size_t y = 0; y < global_cfg.screenrows; ++y) {
        append_to_buffer(ab, "\x1b[K", 3);
        if (!y) {
            char title[192];
            if (!count) {
                snprintf(title, sizeof(title), "Devices 0");
            } else if (global_cfg.screencols >= 68) {
                snprintf(title, sizeof(title),
                         "Devices %zu/%zu | Block devices (/proc/partitions) [Tab: Volume]",
                         choice + 1, count);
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
    if (menu_tab == MENU_TAB_VOLUME) {
        if (menu_vol_in_fs) {
            return global_cfg.screencols < 52
                ? "Enter go | g meta | Bksp up"
                : "Enter open/go | g/F5 metadata | Bksp up | Tab devices | Esc";
        }
        return global_cfg.screencols < 52
            ? "Enter open | g go | Tab dev"
            : "Enter browse/go | Space/g offset | F5 entry | Tab devices | Esc";
    }
    return global_cfg.screencols < 52
        ? "Enter open | Esc cancel"
        : "Up/Down j/k | PgUp/PgDn | Enter open | Tab volume | Esc cancel";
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
