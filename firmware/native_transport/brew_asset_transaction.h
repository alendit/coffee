#ifndef COFFEE_BREW_ASSET_TRANSACTION_H
#define COFFEE_BREW_ASSET_TRANSACTION_H

#include <stdbool.h>

/* Fixed single-file FAT replacement: rename never overwrites an existing
 * destination, so current is moved aside before the verified temp is installed. */
typedef struct {
    void *context;
    bool (*exists)(void *context, const char *path);
    int (*rename)(void *context, const char *from, const char *to);
    int (*remove)(void *context, const char *path);
} coffee_brew_asset_fs_t;

static inline bool coffee_brew_asset_writer_begin(bool *active) {
    if (active == 0 || *active) return false;
    *active = true;
    return true;
}

static inline void coffee_brew_asset_writer_end(bool *active) {
    if (active != 0) *active = false;
}

static inline bool coffee_brew_asset_recover(
    const coffee_brew_asset_fs_t *fs, const char *current,
    const char *backup, const char *temporary, bool *current_exists) {
    if (fs == 0 || fs->exists == 0 || fs->rename == 0 || fs->remove == 0 ||
        current == 0 || backup == 0 || temporary == 0 ||
        current_exists == 0) return false;
    bool has_current = fs->exists(fs->context, current);
    bool has_backup = fs->exists(fs->context, backup);
    if (!has_current && has_backup) {
        if (fs->rename(fs->context, backup, current) != 0) return false;
        has_current = true;
    } else if (has_current && has_backup &&
               fs->remove(fs->context, backup) != 0) {
        return false;
    }
    if (fs->exists(fs->context, temporary))
        (void)fs->remove(fs->context, temporary);
    *current_exists = has_current;
    return true;
}

static inline bool coffee_brew_asset_install(
    const coffee_brew_asset_fs_t *fs, const char *current,
    const char *backup, const char *temporary) {
    if (fs == 0 || fs->exists == 0 || fs->rename == 0 || fs->remove == 0 ||
        current == 0 || backup == 0 || temporary == 0 ||
        !fs->exists(fs->context, temporary)) return false;
    bool had_current = fs->exists(fs->context, current);
    bool moved_current = false;
    if (fs->exists(fs->context, backup) &&
        fs->remove(fs->context, backup) != 0) return false;
    if (had_current) {
        if (fs->rename(fs->context, current, backup) != 0) return false;
        moved_current = true;
    }
    if (fs->rename(fs->context, temporary, current) == 0) {
        if (moved_current) (void)fs->remove(fs->context, backup);
        return true;
    }
    if (moved_current) (void)fs->rename(fs->context, backup, current);
    return false;
}

#endif
