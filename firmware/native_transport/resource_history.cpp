// libc layout, errno and seek constants for the Rust storage owner.
#include <errno.h>
#include <dirent.h>
#include <unistd.h>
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

extern "C" DIR *coffee_dir_open(const char *path) { return opendir(path); }
extern "C" const char *coffee_dir_entry(DIR *dir) {
    const auto *entry = readdir(dir);
    return entry ? entry->d_name : nullptr;
}
extern "C" void coffee_dir_close(DIR *dir) { closedir(dir); }
extern "C" bool coffee_file_exists(const char *path) { return access(path, F_OK) == 0; }

extern "C" size_t coffee_file_read(FILE *file, uint8_t *bytes, size_t capacity, bool *failed) {
    const size_t count = fread(bytes, 1, capacity, file);
    *failed = ferror(file) != 0;
    return count;
}

extern "C" size_t coffee_file_write(FILE *file, const uint8_t *bytes, size_t length,
                                    int *saved_errno, bool *failed) {
    const size_t count = fwrite(bytes, 1, length, file);
    if (count != length) {
        *saved_errno = errno;
        *failed = ferror(file) != 0;
    }
    return count;
}
