/* Key-value store on the kv LittleFS instance, called through the lfs API. */

#include "rp2_kv.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

#include "rp2_fs.h"
#include "rp2_fs_internal.h"

#define MIK__RP2_KV_NAME_MAX 64
/* '/' + ns + '~' + key */
#define MIK__RP2_KV_PATH_MAX (2 * MIK__RP2_KV_NAME_MAX + 3)

static bool mik__rp2_kv_valid(const char* s, bool is_ns) {
    size_t n = s ? strnlen(s, MIK__RP2_KV_NAME_MAX + 1) : 0;
    if (n == 0 || n > MIK__RP2_KV_NAME_MAX || s[0] == '.' || strchr(s, '/') ||
        (is_ns && strchr(s, '~'))) {
        errno = EINVAL;
        return false;
    }
    return true;
}

/* The kv filesystem once ns and key (unless null) are valid. Null with errno otherwise,
 * ENOENT when not mounted. */
static lfs_t* mik__rp2_kv_fs(const char* ns, const char* key) {
    if (!mik__rp2_kv_valid(ns, true) || (key && !mik__rp2_kv_valid(key, false))) {
        return nullptr;
    }
    lfs_t* lfs = mik__rp2_fs_kv_lfs();
    if (!lfs) {
        errno = ENOENT;
    }
    return lfs;
}

static bool mik__rp2_kv_fail(int lfs_err) {
    mik__rp2_fs_fail(lfs_err);
    return false;
}

static void mik__rp2_kv_path(char* out, const char* ns, const char* key) {
    snprintf(out, MIK__RP2_KV_PATH_MAX, "/%s~%s", ns, key);
}

/* The key part of a root entry name in ns, or null. */
static const char* mik__rp2_kv_key_of(const char* name, const char* ns, size_t ns_len) {
    return strncmp(name, ns, ns_len) == 0 && name[ns_len] == '~' ? name + ns_len + 1 : nullptr;
}

bool mik__rp2_kv_set(const char* ns, const char* key, const uint8_t* data, size_t len) {
    lfs_t* lfs = mik__rp2_kv_fs(ns, key);
    if (!lfs) {
        return false;
    }
    char path[MIK__RP2_KV_PATH_MAX];
    mik__rp2_kv_path(path, ns, key);
    /* LittleFS commits a file on close, so readers see the old value or the new one. */
    lfs_file_t file;
    int err = lfs_file_open(lfs, &file, path, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (err < 0) {
        return mik__rp2_kv_fail(err);
    }
    const lfs_ssize_t written = len == 0 ? 0 : lfs_file_write(lfs, &file, data, len);
    err = lfs_file_close(lfs, &file);
    if (written < 0) {
        err = written;
    }
    return err == LFS_ERR_OK || mik__rp2_kv_fail(err);
}

int mik__rp2_kv_get(const char* ns, const char* key, uint8_t* buf, size_t cap) {
    lfs_t* lfs = mik__rp2_kv_fs(ns, key);
    if (!lfs) {
        return -1;
    }
    char path[MIK__RP2_KV_PATH_MAX];
    mik__rp2_kv_path(path, ns, key);
    lfs_file_t file;
    int err = lfs_file_open(lfs, &file, path, LFS_O_RDONLY);
    if (err < 0) {
        return mik__rp2_fs_fail(err);
    }
    lfs_soff_t size = lfs_file_size(lfs, &file);
    if (size > 0 && buf && cap > 0) {
        const size_t n = static_cast<size_t>(size) < cap ? static_cast<size_t>(size) : cap;
        const lfs_ssize_t got = lfs_file_read(lfs, &file, buf, n);
        if (got != static_cast<lfs_ssize_t>(n)) {
            size = got < 0 ? got : LFS_ERR_IO;
        }
    }
    lfs_file_close(lfs, &file);
    return size < 0 ? mik__rp2_fs_fail(size) : static_cast<int>(size);
}

int mik__rp2_kv_delete(const char* ns, const char* key) {
    lfs_t* lfs = mik__rp2_kv_fs(ns, key);
    if (!lfs) {
        return -1;
    }
    char path[MIK__RP2_KV_PATH_MAX];
    mik__rp2_kv_path(path, ns, key);
    int err = lfs_remove(lfs, path);
    if (err == LFS_ERR_NOENT) {
        errno = ENOENT;
        return 0;
    }
    return err < 0 ? mik__rp2_fs_fail(err) : 1;
}

bool mik__rp2_kv_each(const char* ns, MIKRp2KvEachFn fn, void* ud) {
    lfs_t* lfs = mik__rp2_kv_fs(ns, nullptr);
    if (!lfs) {
        return errno == ENOENT;
    }
    const size_t ns_len = strlen(ns);
    lfs_dir_t dir;
    int err = lfs_dir_open(lfs, &dir, "/");
    if (err < 0) {
        return mik__rp2_kv_fail(err);
    }
    struct lfs_info info;
    while ((err = lfs_dir_read(lfs, &dir, &info)) > 0) {
        const char* key = mik__rp2_kv_key_of(info.name, ns, ns_len);
        if (key && key[0] && key[0] != '.') {
            fn(key, ud);
        }
    }
    lfs_dir_close(lfs, &dir);
    return err == LFS_ERR_OK || mik__rp2_kv_fail(err);
}

bool mik__rp2_kv_clear(const char* ns) {
    lfs_t* lfs = mik__rp2_kv_fs(ns, nullptr);
    if (!lfs) {
        return errno == ENOENT;
    }
    const size_t ns_len = strlen(ns);
    char path[MIK__RP2_KV_PATH_MAX];
    /* Reopen after every removal: a directory must not change under lfs_dir_read. */
    for (;;) {
        lfs_dir_t dir;
        int err = lfs_dir_open(lfs, &dir, "/");
        if (err < 0) {
            return mik__rp2_kv_fail(err);
        }
        bool found = false;
        struct lfs_info info;
        while (!found && (err = lfs_dir_read(lfs, &dir, &info)) > 0) {
            found = mik__rp2_kv_key_of(info.name, ns, ns_len) != nullptr;
        }
        lfs_dir_close(lfs, &dir);
        if (!found) {
            return err == LFS_ERR_OK || mik__rp2_kv_fail(err);
        }
        snprintf(path, sizeof(path), "/%s", info.name);
        err = lfs_remove(lfs, path);
        if (err < 0) {
            return mik__rp2_kv_fail(err);
        }
    }
}

bool mik__rp2_kv_usage(size_t* total, size_t* used) {
    lfs_t* lfs = mik__rp2_fs_kv_lfs();
    const lfs_ssize_t blocks = lfs ? lfs_fs_size(lfs) : -1;
    if (blocks < 0) {
        return false;
    }
    *total = MIK_RP2_KV_SIZE;
    *used = static_cast<size_t>(blocks) * MIK_RP2_FS_BLOCK_SIZE;
    return true;
}
