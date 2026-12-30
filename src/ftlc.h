/* What the C library of FTLC lacks. CMakeLists.txt includes this file before each source when
   it builds with FTLC. The numbers are those of x86-64 Linux, the only system supported.
   FTLC skips an #include that it does not know, so a missing constant gives no error: the
   code that depends on it is left out. */
#pragma once

#include <sys/types.h>
#include <unistd.h>

#define SEEK_DATA 3
#define SEEK_HOLE 4
#define BLKGETSIZE64 0x80081272ul

static inline ssize_t flistxattr(int fd, char *names, size_t size) {
    return syscall(196, fd, names, size);
}

static inline ssize_t fgetxattr(int fd, const char *name, void *value, size_t size) {
    return syscall(193, fd, name, value, size);
}

static inline int fsetxattr(int fd, const char *name, const void *value, size_t size, int flags) {
    return (int)syscall(190, fd, name, value, size, flags);
}
