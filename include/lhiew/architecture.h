#pragma once

#include "lhiew/types.h"
#include "lhiew/binary.h"

typedef struct architectureProfile {
    const char *id;              /* Stable command-line name. */
    const char *name;
    architectureSpec spec;
} architectureProfile;

size_t architecture_profile_count(void);
const architectureProfile *architecture_profile(size_t index);
/* Look up an id, ignoring case and accepting '_' for '-'. Nonzero when found. */
int architecture_find(const char *id, size_t *index);
size_t architecture_current_profile(void);
/* Profile decoding the file now, selected or detected; NULL if unsupported. */
const architectureProfile *architecture_active_profile(void);
const char *architecture_current_name(void);
const char *architecture_detection_label(void);
/* How the active profile was chosen: "manual", "auto" or "auto/raw". */
const char *architecture_selection_label(void);
/* Nonzero after setting a status message that the file is an archive to unpack.
   Choosing an architecture by hand says that it is not. */
int architecture_report_archive(void);
void architecture_select(size_t index);
void architecture_detect_file(void);
/* Nonzero after moving the cursor to the detected entry. */
int architecture_jump_to_entry(void);
const binaryInfo *architecture_binary_info(void);
int architecture_region(size_t offset, binaryRegion *region);
int architecture_enum_regions(int (*visit)(const binaryRegion *region, void *ctx),
                              void *ctx);
int architecture_address_to_offset(uint64_t address, size_t *offset);
size_t architecture_alignment(void);
