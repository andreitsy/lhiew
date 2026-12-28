#pragma once

#include <stdio.h>

/* The open file's name with suffix appended, or NULL if it has no sidecar files:
   no file is open, or it is a block device. The caller frees it. */
char *sidecar_path(const char *suffix);

/* Write path through a temporary file beside it, so that a failure leaves the old
   contents alone. write_to returns nonzero on success. Returns zero and sets errno
   on failure. */
int sidecar_replace(const char *path, int (*write_to)(FILE *file, const void *context),
                    const void *context);
