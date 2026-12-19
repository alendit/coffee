// libc layout, errno and seek constants for the Rust storage owner.
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>

extern "C" int coffee_file_size(const char *path, uint64_t *size) {
    struct stat info;
    if (stat(path, &info) != 0) return errno == ENOENT ? 0 : -1;
    if (!S_ISREG(info.st_mode) || info.st_size < 0) return -1;
    *size = static_cast<uint64_t>(info.st_size);
    return 1;
}

extern "C" FILE *coffee_file_open(const char *path, const char *mode, bool *missing) {
    FILE *file = fopen(path, mode);
    *missing = !file && errno == ENOENT;
    return file;
}

extern "C" int coffee_file_remove(const char *path) {
    if (remove(path) == 0) return 1;
    return errno == ENOENT ? 0 : -1;
}

extern "C" bool coffee_file_seek(FILE *file, long offset, bool end) {
    return fseek(file, offset, end ? SEEK_END : SEEK_SET) == 0;
}
