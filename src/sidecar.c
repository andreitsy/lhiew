#include "lhiew/types.h"
#include "lhiew/sidecar.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char *append_suffix(const char *name, const char *suffix) {
    size_t length = strlen(name), extra = strlen(suffix) + 1;
    char *path = length <= SIZE_MAX - extra ? malloc(length + extra) : NULL;
    if (path) {
        memcpy(path, name, length);
        memcpy(path + length, suffix, extra);
    }
    return path;
}

char *sidecar_path(const char *suffix) {
    if (!global_cfg.filename || !global_cfg.filename[0] || global_cfg.is_block_device)
        return NULL;
    return append_suffix(global_cfg.filename, suffix);
}

/* Permissions of the file being replaced, or those a new file would get. */
static int set_permissions(int fd, const struct stat *old) {
    if (old)
        return fchmod(fd, old->st_mode & 0777) == 0;
    mode_t mask = umask(0);
    umask(mask);
    return fchmod(fd, 0666 & ~mask) == 0;
}

int sidecar_replace(const char *path, int (*write_to)(FILE *file, const void *context),
                    const void *context) {
    struct stat old;
    int exists = stat(path, &old) == 0;
    if (!exists && errno != ENOENT)
        return 0;
    if (exists && !S_ISREG(old.st_mode)) {
        errno = EINVAL;
        return 0;
    }
    /* Replace the file that a symbolic link names, not the link. */
    char *resolved = exists ? realpath(path, NULL) : NULL;
    if (exists && !resolved)
        return 0;
    char *temporary = append_suffix(resolved ? resolved : path, ".tmp.XXXXXX");
    int fd = temporary ? mkstemp(temporary) : -1;
    FILE *file = fd >= 0 ? fdopen(fd, "w") : NULL;
    int ok = file && set_permissions(fd, exists ? &old : NULL);
    if (ok) {
        errno = 0;
        ok = write_to(file, context) && fflush(file) == 0 && fsync(fd) == 0;
        if (!ok && !errno)
            errno = EINVAL;
    }
    int error = errno;
    if (file ? fclose(file) != 0 : fd >= 0 && close(fd) != 0) {
        if (ok)
            error = errno;
        ok = 0;
    }
    if (ok && rename(temporary, resolved ? resolved : path) != 0) {
        error = errno;
        ok = 0;
    }
    if (!ok && fd >= 0)
        unlink(temporary);
    free(temporary);
    free(resolved);
    errno = error;
    return ok;
}
