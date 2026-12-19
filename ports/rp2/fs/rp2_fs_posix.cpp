/* newlib syscalls and POSIX calls on top of LittleFS. Fds 0-2 stay on pico_stdio,
 * as in the SDK's newlib_interface.c, whose weak syscalls these replace. With
 * lwIP in the build, socket fds go to lwIP. */

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "pico/stdio.h"
#include "pico/time.h"
#include "rp2_fs.h"
#include "rp2_fs_internal.h"
#if CYW43_LWIP
#include "lwip/sockets.h"
#endif

static_assert(O_RDONLY + 1 == LFS_O_RDONLY && O_WRONLY + 1 == LFS_O_WRONLY &&
              O_RDWR + 1 == LFS_O_RDWR);
static_assert(SEEK_SET == LFS_SEEK_SET && SEEK_CUR == LFS_SEEK_CUR && SEEK_END == LFS_SEEK_END);
static_assert(sizeof(dirent::d_name) > LFS_NAME_MAX);

static constexpr int kFdBase = 3;
static constexpr int kMaxFiles = 8;

/* Slots are claimed with test_and_set, so the table needs no lock of its own.
 * Calls on one fd are serialized by the lfs lock. */
struct MIKRp2File {
    std::atomic_flag used;
    lfs_file_t file;
};

static MIKRp2File files[kMaxFiles];

struct DIR {
    lfs_dir_t dir;
    struct dirent entry;
};

/* ── Fd ranges: stdio, files, then lwIP sockets ───────────────────── */

static bool is_stdio(int fd) {
    return fd >= 0 && fd < kFdBase;
}

#if CYW43_LWIP
static_assert(kFdBase + kMaxFiles <= LWIP_SOCKET_OFFSET);

static bool is_socket(int fd) {
    return fd >= LWIP_SOCKET_OFFSET;
}
#endif

static lfs_file_t* file_from_fd(int fd) {
    if (fd < kFdBase || fd >= kFdBase + kMaxFiles || !files[fd - kFdBase].used.test()) {
        errno = EBADF;
        return nullptr;
    }
    return &files[fd - kFdBase].file;
}

/* ── Helpers ──────────────────────────────────────────────────────── */

int mik__rp2_fs_fail(int lfs_err) {
    switch (lfs_err) {
        case LFS_ERR_NOENT: errno = ENOENT; break;
        case LFS_ERR_EXIST: errno = EEXIST; break;
        case LFS_ERR_NOTDIR: errno = ENOTDIR; break;
        case LFS_ERR_ISDIR: errno = EISDIR; break;
        case LFS_ERR_NOTEMPTY: errno = ENOTEMPTY; break;
        case LFS_ERR_BADF: errno = EBADF; break;
        case LFS_ERR_FBIG: errno = EFBIG; break;
        case LFS_ERR_INVAL: errno = EINVAL; break;
        case LFS_ERR_NOSPC: errno = ENOSPC; break;
        case LFS_ERR_NOMEM: errno = ENOMEM; break;
        case LFS_ERR_NAMETOOLONG: errno = ENAMETOOLONG; break;
        default: errno = EIO; break; /* LFS_ERR_IO, LFS_ERR_CORRUPT */
    }
    return -1;
}

/* The path below the mount point, "/" for the mount point itself. Null with
 * ENOENT when the path is elsewhere or nothing is mounted. */
static const char* lfs_path(const char* path) {
    const size_t n = sizeof(MIK_RP2_FS_MOUNT) - 1;
    if (!mik__rp2_fs_lfs() || strncmp(path, MIK_RP2_FS_MOUNT, n) != 0 ||
        (path[n] != '/' && path[n] != '\0')) {
        errno = ENOENT;
        return nullptr;
    }
    return path[n] ? path + n : "/";
}

/* lfs_remove takes files and directories alike; POSIX callers expect
 * EISDIR from unlink and ENOTDIR from rmdir. */
static int remove_entry(const char* path, bool want_dir) {
    const char* rel = lfs_path(path);
    if (!rel) {
        return -1;
    }
    struct lfs_info info;
    int err = lfs_stat(mik__rp2_fs_lfs(), rel, &info);
    if (err < 0) {
        return mik__rp2_fs_fail(err);
    }
    if ((info.type == LFS_TYPE_DIR) != want_dir) {
        errno = want_dir ? ENOTDIR : EISDIR;
        return -1;
    }
    err = lfs_remove(mik__rp2_fs_lfs(), rel);
    return err < 0 ? mik__rp2_fs_fail(err) : 0;
}

extern "C" {

/* ── newlib syscalls ──────────────────────────────────────────────── */

int _open(const char* path, int flags, ...) {
    const char* rel = lfs_path(path);
    if (!rel) {
        return -1;
    }
    int lfs_flags = (flags & O_ACCMODE) + 1;
    if (flags & O_CREAT) lfs_flags |= LFS_O_CREAT;
    if (flags & O_EXCL) lfs_flags |= LFS_O_EXCL;
    if (flags & O_TRUNC) lfs_flags |= LFS_O_TRUNC;
    if (flags & O_APPEND) lfs_flags |= LFS_O_APPEND;

    for (int i = 0; i < kMaxFiles; i++) {
        if (files[i].used.test_and_set()) {
            continue;
        }
        int err = lfs_file_open(mik__rp2_fs_lfs(), &files[i].file, rel, lfs_flags);
        if (err < 0) {
            files[i].used.clear();
            return mik__rp2_fs_fail(err);
        }
        return kFdBase + i;
    }
    errno = ENFILE;
    return -1;
}

int _close(int fd) {
#if CYW43_LWIP
    if (is_socket(fd)) {
        return closesocket(fd);
    }
#endif
    lfs_file_t* file = file_from_fd(fd);
    if (!file) {
        return -1;
    }
    int err = lfs_file_close(mik__rp2_fs_lfs(), file);
    files[fd - kFdBase].used.clear();
    return err < 0 ? mik__rp2_fs_fail(err) : 0;
}

int _read(int fd, void* buf, size_t len) {
    if (fd == STDIN_FILENO) {
        return stdio_get_until(static_cast<char*>(buf), static_cast<int>(len),
                               at_the_end_of_time);
    }
#if CYW43_LWIP
    if (is_socket(fd)) {
        return static_cast<int>(lwip_read(fd, buf, len));
    }
#endif
    lfs_file_t* file = file_from_fd(fd);
    if (!file) {
        return -1;
    }
    lfs_ssize_t n = lfs_file_read(mik__rp2_fs_lfs(), file, buf, len);
    return n < 0 ? mik__rp2_fs_fail(n) : n;
}

int _write(int fd, const void* buf, size_t len) {
    if (fd == STDOUT_FILENO || fd == STDERR_FILENO) {
        stdio_put_string(static_cast<const char*>(buf), static_cast<int>(len), false, true);
        return static_cast<int>(len);
    }
#if CYW43_LWIP
    if (is_socket(fd)) {
        return static_cast<int>(lwip_write(fd, buf, len));
    }
#endif
    lfs_file_t* file = file_from_fd(fd);
    if (!file) {
        return -1;
    }
    lfs_ssize_t n = lfs_file_write(mik__rp2_fs_lfs(), file, buf, len);
    return n < 0 ? mik__rp2_fs_fail(n) : n;
}

off_t _lseek(int fd, off_t pos, int whence) {
    if (is_stdio(fd)) {
        errno = ESPIPE;
        return -1;
    }
    lfs_file_t* file = file_from_fd(fd);
    if (!file) {
        return -1;
    }
    lfs_soff_t off = lfs_file_seek(mik__rp2_fs_lfs(), file, pos, whence);
    return off < 0 ? mik__rp2_fs_fail(off) : off;
}

int _fstat(int fd, struct stat* st) {
    memset(st, 0, sizeof(*st));
    if (is_stdio(fd)) {
        st->st_mode = S_IFCHR;
        return 0;
    }
    lfs_file_t* file = file_from_fd(fd);
    if (!file) {
        return -1;
    }
    lfs_soff_t size = lfs_file_size(mik__rp2_fs_lfs(), file);
    if (size < 0) {
        return mik__rp2_fs_fail(size);
    }
    st->st_mode = S_IFREG | 0644;
    st->st_size = size;
    return 0;
}

int _stat(const char* path, struct stat* st) {
    const char* rel = lfs_path(path);
    if (!rel) {
        return -1;
    }
    struct lfs_info info;
    int err = lfs_stat(mik__rp2_fs_lfs(), rel, &info);
    if (err < 0) {
        return mik__rp2_fs_fail(err);
    }
    memset(st, 0, sizeof(*st));
    if (info.type == LFS_TYPE_DIR) {
        st->st_mode = S_IFDIR | 0755;
    } else {
        st->st_mode = S_IFREG | 0644;
        st->st_size = info.size;
    }
    return 0;
}

int _unlink(const char* path) {
    return remove_entry(path, false);
}

int _isatty(int fd) {
    return is_stdio(fd);
}

/* ── POSIX calls newlib has no syscall hook for ───────────────────── */

/* newlib's rename is link + unlink, which is neither atomic nor possible here. */
int rename(const char* from, const char* to) {
    const char* rel_from = lfs_path(from);
    const char* rel_to = lfs_path(to);
    if (!rel_from || !rel_to) {
        return -1;
    }
    int err = lfs_rename(mik__rp2_fs_lfs(), rel_from, rel_to);
    return err < 0 ? mik__rp2_fs_fail(err) : 0;
}

int mkdir(const char* path, mode_t mode) {
    (void)mode;
    const char* rel = lfs_path(path);
    if (!rel) {
        return -1;
    }
    int err = lfs_mkdir(mik__rp2_fs_lfs(), rel);
    return err < 0 ? mik__rp2_fs_fail(err) : 0;
}

int rmdir(const char* path) {
    return remove_entry(path, true);
}

#if CYW43_LWIP
/* newlib's fcntl only sets ENOSYS. Sockets take F_GETFL/F_SETFL (O_NONBLOCK). */
int fcntl(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    int arg = va_arg(ap, int);
    va_end(ap);
    if (is_socket(fd)) {
        return lwip_fcntl(fd, cmd, arg);
    }
    errno = ENOSYS;
    return -1;
}
#endif

int fsync(int fd) {
    if (is_stdio(fd)) {
        stdio_flush();
        return 0;
    }
    lfs_file_t* file = file_from_fd(fd);
    if (!file) {
        return -1;
    }
    int err = lfs_file_sync(mik__rp2_fs_lfs(), file);
    return err < 0 ? mik__rp2_fs_fail(err) : 0;
}

DIR* opendir(const char* path) {
    const char* rel = lfs_path(path);
    if (!rel) {
        return nullptr;
    }
    DIR* dir = static_cast<DIR*>(malloc(sizeof(DIR)));
    if (!dir) {
        errno = ENOMEM;
        return nullptr;
    }
    int err = lfs_dir_open(mik__rp2_fs_lfs(), &dir->dir, rel);
    if (err < 0) {
        free(dir);
        mik__rp2_fs_fail(err);
        return nullptr;
    }
    return dir;
}

/* Skips "." and "..", as ESP-IDF's littlefs VFS does. */
struct dirent* readdir(DIR* dir) {
    struct lfs_info info;
    int res;
    do {
        res = lfs_dir_read(mik__rp2_fs_lfs(), &dir->dir, &info);
    } while (res > 0 && (strcmp(info.name, ".") == 0 || strcmp(info.name, "..") == 0));
    if (res <= 0) {
        if (res < 0) {
            mik__rp2_fs_fail(res);
        }
        return nullptr;
    }
    dir->entry.d_type = info.type == LFS_TYPE_DIR ? DT_DIR : DT_REG;
    strcpy(dir->entry.d_name, info.name);
    return &dir->entry;
}

int closedir(DIR* dir) {
    int err = lfs_dir_close(mik__rp2_fs_lfs(), &dir->dir);
    free(dir);
    return err < 0 ? mik__rp2_fs_fail(err) : 0;
}

} /* extern "C" */
