#include "brew_asset_transaction.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *paths[4];
    char *contents[4];
    int fail_rename_at;
    int rename_calls;
} fake_fs_t;

static int find_path(fake_fs_t *fs, const char *path) {
    for (int i = 0; i < 4; ++i) {
        if (fs->paths[i] != NULL && strcmp(fs->paths[i], path) == 0) return i;
    }
    return -1;
}

static bool exists(void *context, const char *path) {
    fake_fs_t *fs = context;
    int index = find_path(fs, path);
    return index >= 0 && fs->contents[index] != NULL;
}

static int rename_path(void *context, const char *from, const char *to) {
    fake_fs_t *fs = context;
    if (++fs->rename_calls == fs->fail_rename_at) return -1;
    int source = find_path(fs, from);
    int destination = find_path(fs, to);
    if (source < 0 || destination < 0 || fs->contents[source] == NULL ||
        fs->contents[destination] != NULL) return -1;
    fs->contents[destination] = fs->contents[source];
    fs->contents[source] = NULL;
    return 0;
}

static int remove_path(void *context, const char *path) {
    fake_fs_t *fs = context;
    int index = find_path(fs, path);
    if (index < 0 || fs->contents[index] == NULL) return -1;
    fs->contents[index] = NULL;
    return 0;
}

static void require(bool condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
}

static coffee_brew_asset_fs_t ops(fake_fs_t *fs) {
    coffee_brew_asset_fs_t result = {fs, exists, rename_path, remove_path};
    return result;
}

int main(void) {
    const char *current = "/sd/brew/algorithm.so";
    const char *backup = "/sd/brew/algorithm.so.prev";
    const char *temporary = "/sd/brew/algorithm.so.tmp";
    fake_fs_t fs = {{current, backup, temporary, NULL},
                    {"old", NULL, "new", NULL}, 0, 0};
    coffee_brew_asset_fs_t filesystem = ops(&fs);
    bool writer_active = false;
    require(coffee_brew_asset_writer_begin(&writer_active),
            "first asset writer reserves sink");
    require(!coffee_brew_asset_writer_begin(&writer_active),
            "competing asset writer is rejected");
    coffee_brew_asset_writer_end(&writer_active);
    require(coffee_brew_asset_writer_begin(&writer_active),
            "aborted writer reservation can be reused");
    coffee_brew_asset_writer_end(&writer_active);
    require(coffee_brew_asset_install(&filesystem, current, backup, temporary),
            "verified same-path replacement");
    require(strcmp(fs.contents[0], "new") == 0 && fs.contents[1] == NULL &&
            fs.contents[2] == NULL, "new current selected and backup removed");

    fs.contents[0] = "old";
    fs.contents[2] = "candidate";
    fs.rename_calls = 0;
    fs.fail_rename_at = 2;
    require(!coffee_brew_asset_install(&filesystem, current, backup, temporary),
            "failed temp install is reported");
    require(strcmp(fs.contents[0], "old") == 0 && fs.contents[1] == NULL &&
            strcmp(fs.contents[2], "candidate") == 0,
            "reported failure restores prior current");

    fs.contents[0] = NULL;
    fs.contents[1] = NULL;
    fs.contents[2] = "default-module";
    fs.rename_calls = 0;
    fs.fail_rename_at = 0;
    require(coffee_brew_asset_install(&filesystem, current, backup, temporary),
            "install initial default module when path is absent");
    require(strcmp(fs.contents[0], "default-module") == 0,
            "initial module becomes fixed current file");

    fs.contents[0] = NULL;
    fs.contents[1] = "prior-before-interruption";
    fs.contents[2] = "partial-temp";
    fs.fail_rename_at = 0;
    fs.rename_calls = 0;
    bool has_current = false;
    require(coffee_brew_asset_recover(&filesystem, current, backup, temporary,
                                      &has_current), "recover interrupted install");
    require(has_current && strcmp(fs.contents[0], "prior-before-interruption") == 0 &&
            fs.contents[1] == NULL && fs.contents[2] == NULL,
            "missing current restores backup and ignores temp");

    fs.contents[0] = "new-installed-before-cleanup";
    fs.contents[1] = "old-backup";
    fs.contents[2] = NULL;
    require(coffee_brew_asset_recover(&filesystem, current, backup, temporary,
                                      &has_current), "recover committed install");
    require(has_current && strcmp(fs.contents[0], "new-installed-before-cleanup") == 0 &&
            fs.contents[1] == NULL, "current wins after install commit");
    puts("PASS FAT backup/rename, reported rollback, and both interruption recovery states");
    return 0;
}
