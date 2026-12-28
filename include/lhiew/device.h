#pragma once

#include "lhiew/append_buffer.h"

#include <stddef.h>
#include <stdint.h>

#define DEVICE_NAME_MAX        64
#define DEVICE_PATH_MAX        80
#define DEVICE_SIZE_STR_MAX    32
#define DEVICE_JOURNAL_PATH_MAX 512
#define DEVICE_JOURNAL_MAGIC   "LHIEWDEVJRN"
#define DEVICE_JOURNAL_VERSION 2u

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

/* Interactive Alt-F3 Device menu hooks. */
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
