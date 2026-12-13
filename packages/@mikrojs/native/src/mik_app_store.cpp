#include "mikrojs/app_store.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "mikrojs/platform.h"

namespace {

bool path_exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

/* `stat` succeeds for a regular file too; the staged app must be a directory. */
static bool dir_exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Deepest tree this will descend into. Builds are 2-3 levels; the untar path
 * caps member depth well below this. The bound exists so a tree left by an
 * older firmware (or a hostile archive that predates the cap) cannot overflow
 * the main task stack here, because this runs from boot recovery: a panic
 * would reboot straight back into the same call and never reach the install
 * budget. Past the bound the tree is left on disk, which fails the next
 * install instead of bricking the device. */
constexpr int kMaxDepth = 32;

bool rmdir_recursive_at(char* path, size_t cap, int depth, int* first_errno);

/* Remove what the directory in `path` holds, leaving the directory. `path` is
 * a mutable buffer of `cap` bytes; each level appends into it and truncates on
 * the way out, so a frame costs a few dozen bytes rather than a 512-byte path
 * of its own. `first_errno` keeps the first failure. */
void remove_entries_at(char* path, size_t cap, int depth, int* first_errno) {
    const MIKPlatform* platform = MIK_GetPlatform();
    const size_t base = strlen(path);

    DIR* dir = opendir(path);
    if (!dir) {
        if (*first_errno == 0) *first_errno = errno;
        return;
    }
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        if (platform->feed_watchdog) platform->feed_watchdog();

        const int n = snprintf(path + base, cap - base, "/%s", entry->d_name);
        if (n < 0 || (size_t)n >= cap - base) {
            path[base] = 0;  /* would truncate to a different path; skip it */
            continue;
        }

        struct stat st;
        if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (depth < kMaxDepth) rmdir_recursive_at(path, cap, depth + 1, first_errno);
        } else if (unlink(path) != 0 && *first_errno == 0) {
            *first_errno = errno;
        }
        path[base] = 0;
    }
    closedir(dir);
}

/* Returns true when the directory in `path` is gone. */
bool rmdir_recursive_at(char* path, size_t cap, int depth, int* first_errno) {
    remove_entries_at(path, cap, depth, first_errno);
    if (rmdir(path) == 0) return true;
    if (*first_errno == 0) *first_errno = errno;
    return false;
}

}  // namespace

bool mik__rmdir_recursive(const char* path) {
    char buf[512];
    const size_t n = strlen(path);
    if (n >= sizeof(buf)) {
        errno = ENAMETOOLONG;
        return false;
    }
    if (!path_exists(path)) return true;
    memcpy(buf, path, n + 1);
    int first_errno = 0;
    if (rmdir_recursive_at(buf, sizeof(buf), 0, &first_errno)) return true;
    errno = first_errno;
    return false;
}

bool mik__empty_dir(const char* path) {
    char buf[512];
    const size_t n = strlen(path);
    if (n >= sizeof(buf)) {
        errno = ENAMETOOLONG;
        return false;
    }
    memcpy(buf, path, n + 1);
    int first_errno = 0;
    remove_entries_at(buf, sizeof(buf), 0, &first_errno);
    errno = first_errno;
    return first_errno == 0;
}

bool mik__mkdirs(const char* path) {
    char tmp[512];
    const size_t n = strlen(path);
    if (n == 0 || n >= sizeof(tmp)) {
        errno = n == 0 ? EINVAL : ENAMETOOLONG;
        return false;
    }
    memcpy(tmp, path, n + 1);

    int first_errno = 0;
    for (char* p = tmp + 1;; p++) {
        if (*p != '/' && *p != '\0') continue;
        const char saved = *p;
        *p = '\0';
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
            /* A prefix that is there anyway (a mount point may not answer
             * EEXIST) must not hide the errno of the one that is missing. */
            const int e = errno;
            if (first_errno == 0 && !dir_exists(tmp)) first_errno = e;
        }
        *p = saved;
        if (saved == '\0') break;
    }

    if (dir_exists(path)) return true;
    errno = first_errno ? first_errno : ENOTDIR;
    return false;
}

MIKAppCommitResult mik__app_commit(const char* base, bool erased) {
    char app[512];
    char tmp[512];
    char old[512];
    snprintf(app, sizeof(app), "%s" MIK_APP_DIR, base);
    snprintf(tmp, sizeof(tmp), "%s" MIK_STAGING_DIR, base);
    snprintf(old, sizeof(old), "%s" MIK_ROLLBACK_DIR, base);

    /* If nothing was staged, leave the live app untouched and just clean up. */
    if (!dir_exists(tmp)) {
        (void)mik__rmdir_recursive(old);
        return MIK_APP_COMMIT_OK;
    }

    /* Atomic swap: staging dir → app dir */
    if (path_exists(app) && !erased) {
        (void)mik__rmdir_recursive(old);
        if (rename(app, old) != 0) {
            return MIK_APP_COMMIT_STASH_FAILED;
        }
    }

    if (rename(tmp, app) != 0) {
        if (path_exists(old)) {
            rename(old, app);
        }
        return MIK_APP_COMMIT_SWAP_FAILED;
    }

    (void)mik__rmdir_recursive(old);
    return MIK_APP_COMMIT_OK;
}

void mik__app_recover(const char* base) {
    char app[512];
    char tmp[512];
    char old[512];
    snprintf(app, sizeof(app), "%s" MIK_APP_DIR, base);
    snprintf(tmp, sizeof(tmp), "%s" MIK_STAGING_DIR, base);
    snprintf(old, sizeof(old), "%s" MIK_ROLLBACK_DIR, base);

    bool has_app = path_exists(app);
    bool has_old = path_exists(old);
    bool has_tmp = path_exists(tmp);

    if (!has_app && has_old) {
        rename(old, app);
    } else if (has_old) {
        (void)mik__rmdir_recursive(old);
    }

    if (has_tmp) {
        (void)mik__rmdir_recursive(tmp);
    }
}

long mik__file_size(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    return (long)st.st_size;
}

bool mik__fs_space(long* total, long* free_bytes) {
    const MIKPlatform* p = MIK_GetPlatform();
    size_t t = 0;
    size_t u = 0;
    if (!p || !p->get_fs_info || !p->get_fs_info("user", &t, &u)) return false;
    *total = (long)t;
    *free_bytes = t > u ? (long)(t - u) : 0;
    return true;
}

char* mik__join_paths(const char* base, const char* const* suffixes, size_t count,
                      const char** const* slots) {
    const size_t base_len = strlen(base);
    size_t total = 0;
    for (size_t i = 0; i < count; i++) total += base_len + strlen(suffixes[i]) + 1;
    char* block = static_cast<char*>(malloc(total));
    if (!block) return nullptr;
    size_t at = 0;
    for (size_t i = 0; i < count; i++) {
        *slots[i] = block + at;
        at += (size_t)snprintf(block + at, total - at, "%s%s", base, suffixes[i]) + 1;
    }
    return block;
}
