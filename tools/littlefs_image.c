/* Build or resize configuration images with the firmware LittleFS2 implementation. */
#include "lfs2.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { unsigned char *data; size_t size; } image_t;
static size_t files_copied, bytes_copied;

static int read_block(const struct lfs2_config *c, lfs2_block_t block,
                      lfs2_off_t off, void *buffer, lfs2_size_t size) {
    image_t *image = c->context;
    size_t pos = (size_t)block * c->block_size + off;
    if (pos > image->size || size > image->size - pos) return LFS2_ERR_IO;
    memcpy(buffer, image->data + pos, size);
    return 0;
}
static int write_block(const struct lfs2_config *c, lfs2_block_t block,
                       lfs2_off_t off, const void *buffer, lfs2_size_t size) {
    image_t *image = c->context;
    size_t pos = (size_t)block * c->block_size + off;
    if (pos > image->size || size > image->size - pos) return LFS2_ERR_IO;
    memcpy(image->data + pos, buffer, size);
    return 0;
}
static int erase_block(const struct lfs2_config *c, lfs2_block_t block) {
    image_t *image = c->context;
    size_t pos = (size_t)block * c->block_size;
    if (pos > image->size || c->block_size > image->size - pos) return LFS2_ERR_IO;
    memset(image->data + pos, 255, c->block_size);
    return 0;
}
static int sync_image(const struct lfs2_config *c) { (void)c; return 0; }
static void configure(struct lfs2_config *c, image_t *image) {
    memset(c, 0, sizeof(*c));
    c->context = image;
    c->read = read_block;
    c->prog = write_block;
    c->erase = erase_block;
    c->sync = sync_image;
    c->read_size = 128;
    c->prog_size = 128;
    c->block_size = 4096;
    c->block_count = image->size / 4096;
    c->block_cycles = 100;
    c->cache_size = 512;
    c->lookahead_size = 32;
}
static int copy_tree(lfs2_t *source, lfs2_t *target, const char *parent, int verify) {
    lfs2_dir_t dir;
    int result = lfs2_dir_open(source, &dir, parent);
    if (result < 0) return result;
    struct lfs2_info info;
    while ((result = lfs2_dir_read(source, &dir, &info)) > 0) {
        if (!strcmp(info.name, ".") || !strcmp(info.name, "..")) continue;
        if (!strcmp(parent, "/") &&
            (!strcmp(info.name, "releases") || !strcmp(info.name, "browser"))) continue;
        char path[4096];
        int length = snprintf(path, sizeof(path), "%s%s%s", parent,
                              strcmp(parent, "/") ? "/" : "", info.name);
        if (length < 0 || (size_t)length >= sizeof(path)) { result = LFS2_ERR_NAMETOOLONG; break; }
        if (info.type == LFS2_TYPE_DIR) {
            struct lfs2_info check;
            if (verify && ((result = lfs2_stat(target, path, &check)) < 0 ||
                           check.type != LFS2_TYPE_DIR)) {
                result = LFS2_ERR_CORRUPT; break;
            }
            if (!verify && (result = lfs2_mkdir(target, path)) < 0) break;
            result = copy_tree(source, target, path, verify);
        } else if (info.type == LFS2_TYPE_REG) {
            lfs2_file_t input, output;
            result = lfs2_file_open(source, &input, path, LFS2_O_RDONLY);
            if (result < 0) break;
            result = lfs2_file_open(target, &output, path,
                verify ? LFS2_O_RDONLY : LFS2_O_WRONLY | LFS2_O_CREAT | LFS2_O_EXCL);
            if (result >= 0) {
                unsigned char buffer[512], check[512];
                lfs2_ssize_t count;
                while ((count = lfs2_file_read(source, &input, buffer, sizeof(buffer))) > 0) {
                    if (verify) {
                        if (lfs2_file_read(target, &output, check, count) != count ||
                            memcmp(buffer, check, count)) { result = LFS2_ERR_CORRUPT; break; }
                    } else if (lfs2_file_write(target, &output, buffer, count) != count) {
                        result = LFS2_ERR_NOSPC; break;
                    }
                }
                if (count < 0) result = count;
                if (result >= 0 && verify && lfs2_file_read(target, &output, check, 1) != 0)
                    result = LFS2_ERR_CORRUPT;
                int closed = lfs2_file_close(target, &output);
                if (result >= 0 && closed < 0) result = closed;
            }
            int closed = lfs2_file_close(source, &input);
            if (result >= 0 && closed < 0) result = closed;
            if (!verify && result >= 0) { ++files_copied; bytes_copied += info.size; }
        } else result = LFS2_ERR_CORRUPT;
        if (result < 0) break;
    }
    int closed = lfs2_dir_close(source, &dir);
    return result < 0 ? result : closed;
}
// Entries are relative to the host staging directory, in parent-first order.
static int transfer(lfs2_t *fs, const char *path, int verify) {
    if (path[strlen(path) - 1] == '/') {
        if (!verify) return lfs2_mkdir(fs, path);
        struct lfs2_info info;
        return lfs2_stat(fs, path, &info) == 0 && info.type == LFS2_TYPE_DIR
            ? 0 : LFS2_ERR_CORRUPT;
    }
    FILE *source = fopen(path, "rb");
    if (!source) return LFS2_ERR_IO;
    lfs2_file_t file;
    int result = lfs2_file_open(fs, &file, path, verify ? LFS2_O_RDONLY :
                                LFS2_O_WRONLY | LFS2_O_CREAT | LFS2_O_EXCL);
    if (!result) {
        unsigned char bytes[512], check[512];
        size_t count;
        while ((count = fread(bytes, 1, sizeof(bytes), source))) {
            if (verify) {
                if (lfs2_file_read(fs, &file, check, count) != (lfs2_ssize_t)count ||
                    memcmp(bytes, check, count)) { result = LFS2_ERR_CORRUPT; break; }
            } else if (lfs2_file_write(fs, &file, bytes, count) != (lfs2_ssize_t)count) {
                result = LFS2_ERR_NOSPC; break;
            }
        }
        if (ferror(source)) result = LFS2_ERR_IO;
        if (!result && verify && lfs2_file_read(fs, &file, check, 1) != 0)
            result = LFS2_ERR_CORRUPT;
        int closed = lfs2_file_close(fs, &file);
        if (!result) result = closed;
    }
    fclose(source);
    return result;
}

static int pack(int argc, char **argv, size_t size) {
    image_t image = {malloc(size), size};
    if (!image.data) return 2;
    struct lfs2_config cfg;
    configure(&cfg, &image);
    lfs2_t fs;
    int result = 0;
    if (!strcmp(argv[1], "--create")) {
        memset(image.data, 255, size);
        result = lfs2_format(&fs, &cfg);
    } else {
        FILE *input = fopen(argv[2], "rb");
        if (!input || fread(image.data, 1, size, input) != size ||
            fgetc(input) != EOF || ferror(input) || fclose(input)) return 2;
    }
    for (int verify = 0; !result && verify < 2; ++verify) {
        result = lfs2_mount(&fs, &cfg);
        for (int i = 4; !result && i < argc; ++i)
            result = transfer(&fs, argv[i], verify);
        if (!result) result = lfs2_unmount(&fs);
    }
    if (result) { fprintf(stderr, "configuration image failed: %d\n", result); return 1; }
    FILE *output = fopen(argv[2], "wb");
    if (!output || fwrite(image.data, 1, size, output) != size || fclose(output)) return 2;
    free(image.data);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    char *end;
    unsigned long target_size = strtoul(argv[3], &end, 0);
    if (*end || !target_size || target_size % 4096) return 2;
    if (!strcmp(argv[1], "--create") || !strcmp(argv[1], "--add"))
        return pack(argc, argv, target_size);
    if (argc != 4) return 2;
    FILE *input = fopen(argv[1], "rb");
    if (!input || fseek(input, 0, SEEK_END)) return 2;
    long length = ftell(input);
    if (length <= 0 || length % 4096) return 2;
    image_t old = { malloc(length), (size_t)length };
    image_t next = { malloc(target_size), target_size };
    if (!old.data || !next.data || fseek(input, 0, SEEK_SET) ||
        fread(old.data, 1, old.size, input) != old.size || fclose(input)) return 2;
    memset(next.data, 255, next.size);
    struct lfs2_config from, to;
    configure(&from, &old); configure(&to, &next);
    lfs2_t source, target;
    int result = lfs2_mount(&source, &from);
    if (!result) result = lfs2_format(&target, &to);
    if (!result) result = lfs2_mount(&target, &to);
    if (!result) result = copy_tree(&source, &target, "/", 0);
    if (!result) result = lfs2_unmount(&target);
    if (!result) result = lfs2_mount(&target, &to);
    if (!result) result = copy_tree(&source, &target, "/", 1);
    if (!result) result = lfs2_unmount(&target);
    if (!result) result = lfs2_unmount(&source);
    if (result) { fprintf(stderr, "configuration repack failed: %d\n", result); return 1; }
    FILE *output = fopen(argv[2], "wb");
    if (!output || fwrite(next.data, 1, next.size, output) != next.size || fclose(output)) return 2;
    printf("verified %zu files, %zu content bytes\n", files_copied, bytes_copied);
    free(old.data); free(next.data);
    return 0;
}
