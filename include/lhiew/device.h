#pragma once

#include "lhiew/append_buffer.h"
#include "lhiew/byte_source.h"

#include <stddef.h>
#include <stdint.h>

#define DEVICE_NAME_MAX         64
#define DEVICE_PATH_MAX         80
#define DEVICE_SIZE_STR_MAX     32
#define DEVICE_JOURNAL_PATH_MAX 512
#define DEVICE_JOURNAL_MAGIC    "LHIEWDEVJRN"
#define DEVICE_JOURNAL_VERSION  2u

#define DEVICE_MAX_PARTITIONS   256u
#define DEVICE_MAX_EBR_LOGICAL  128u
#define DEVICE_MAX_DIR_ENTRIES  4096u
#define DEVICE_MAX_CHAIN_STEPS  4096u
#define DEVICE_MAX_DIR_BLOCKS   1024u
#define DEVICE_DIR_STACK_MAX    32u
#define DEVICE_PART_NAME_MAX    80
#define DEVICE_PART_TYPE_MAX    48
#define DEVICE_FS_NAME_MAX      128

typedef struct deviceEntry {
    unsigned int dev_major;
    unsigned int dev_minor;
    uint64_t     blocks_1k;   /* 1024-byte blocks reported by /proc/partitions */
    uint64_t     size_bytes;  /* blocks_1k * 1024 */
    char         name[DEVICE_NAME_MAX];
    char         path[DEVICE_PATH_MAX];
    char         size_str[DEVICE_SIZE_STR_MAX];
    int          is_partition;
} deviceEntry;

typedef struct deviceList {
    deviceEntry *items;
    size_t       count;
    size_t       capacity;
} deviceList;

typedef struct deviceRollbackRecord {
    uint64_t offset;
    uint32_t length;
    uint8_t *original_bytes;     /* What the save replaced. */
    uint8_t *written_bytes;      /* What it put there. */
} deviceRollbackRecord;

typedef struct deviceRollbackJournal {
    uint64_t              device_size;
    uint64_t              rdev;
    char                  device_path[256];
    deviceRollbackRecord *records;
    size_t                record_count;
} deviceRollbackJournal;

typedef enum devicePartScheme {
    DEVICE_SCHEME_NONE = 0,
    DEVICE_SCHEME_MBR,
    DEVICE_SCHEME_GPT,
} devicePartScheme;

typedef enum deviceFsKind {
    DEVICE_FS_NONE = 0,
    DEVICE_FS_FAT12,
    DEVICE_FS_FAT16,
    DEVICE_FS_FAT32,
    DEVICE_FS_EXT2,
    DEVICE_FS_EXT3,
    DEVICE_FS_EXT4,
    DEVICE_FS_NTFS,
    DEVICE_FS_EXFAT,
    DEVICE_FS_SWAP,
} deviceFsKind;

typedef struct devicePartition {
    unsigned int index;       /* 1-based partition number (#1, #2, ...). */
    uint64_t     offset;      /* Byte offset of partition start on disk. */
    uint64_t     size;        /* Byte length of partition. */
    uint64_t     meta_offset; /* Byte offset of raw MBR/EBR/GPT entry. */
    int          is_logical;  /* Nonzero for MBR/EBR logical partitions. */
    int          bootable;    /* Nonzero if active/bootable flag is set. */
    deviceFsKind fs_kind;     /* Detected filesystem in [offset, offset + size). */
    char         type_str[DEVICE_PART_TYPE_MAX];
    char         name[DEVICE_PART_NAME_MAX];
} devicePartition;

typedef struct devicePartitionList {
    devicePartScheme scheme;
    uint32_t         sector_size;
    devicePartition *items;
    size_t           count;
    size_t           capacity;
} devicePartitionList;

typedef struct deviceFsEntry {
    char     name[DEVICE_FS_NAME_MAX];
    int      is_dir;
    uint64_t size_bytes;
    uint64_t data_offset; /* Byte offset of first data cluster/block, or meta_offset. */
    uint64_t meta_offset; /* Byte offset of raw 32-byte FAT dir entry or ext inode. */
    uint64_t dir_id;      /* Cluster number (FAT) or inode number (ext) for subdirs. */
} deviceFsEntry;

typedef struct deviceFsDirList {
    deviceFsKind   fs_kind;
    uint64_t       root_dir_id;
    deviceFsEntry *items;
    size_t         count;
    size_t         capacity;
} deviceFsDirList;

/* Format a byte count as a human-readable binary size (B, KiB..EiB). */
void device_format_size(uint64_t bytes, char *out, size_t out_size);

/* Parse Linux /proc/partitions text into out. Malformed or overflowing rows are
   skipped; returns 1 on success, 0 on invalid arguments or allocation failure. */
int  device_list_parse_partitions(const char *text, deviceList *out);

/* Read a partitions file at proc_path (or /proc/partitions via device_enumerate).
   Returns 1 with an empty list if the file is unavailable; 0 on allocation error. */
int  device_enumerate_from_file(const char *proc_path, deviceList *out);
int  device_enumerate(deviceList *out);
void device_list_free(deviceList *list);

/* Bounded partition table (GPT / MBR + EBR) and filesystem (FAT12/16/32, ext2/3/4)
   parsers over a byteSource. Pass dir_id == 0 (or root_dir_id) for the root directory. */
const char  *device_fs_kind_name(deviceFsKind kind);
int          device_fs_is_browsable(deviceFsKind kind);
int          device_scan_partitions(byteSource *src, devicePartitionList *out);
void         device_partition_list_free(devicePartitionList *list);
deviceFsKind device_fs_detect(byteSource *src, uint64_t vol_offset, uint64_t vol_size);
int          device_fs_list_dir(byteSource *src, uint64_t vol_offset, uint64_t vol_size,
                                uint64_t dir_id, deviceFsDirList *out);
void         device_fs_dir_free(deviceFsDirList *list);

/* Compact journaled rollback file for block-device editing. */
int  device_journal_default_path(const char *device_path, char *out, size_t out_size);
int  device_journal_write(const char *path, const deviceRollbackJournal *journal);
int  device_journal_read(const char *path, deviceRollbackJournal *out);
/* Check that the open file is the one the journal describes: it has the same size, and
   each byte is still the one saved, or the original where the save or an earlier
   restore stopped halfway. Reports any difference in the status message. Restoring
   means staging original_bytes, which makes a restore an ordinary edit. */
int  device_journal_matches_file(const deviceRollbackJournal *journal);
void device_journal_free(deviceRollbackJournal *journal);

/* Interactive Alt-F3 Device & Volume Browser menu hooks. */
void        device_menu_open(void);
void        device_menu_open_with(const deviceList *list);
void        device_menu_close(void);
void        device_menu_keypress(int key);
void        device_menu_draw(append_buffer *ab);
const char *device_menu_message(void);

/* Interactive confirmation prompt before enabling block-device editing. */
void        device_write_prompt_open(int from_disasm);
void        device_write_prompt_keypress(int key);
void        device_write_prompt_draw(append_buffer *ab);
const char *device_write_prompt_message(void);
