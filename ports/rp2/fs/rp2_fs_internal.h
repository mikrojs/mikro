/* Shared between rp2_fs.cpp, rp2_fs_posix.cpp and kv/rp2_kv.cpp. */
#pragma once

#include "lfs.h"

/* The mounted filesystem, or nullptr before a successful mount. */
lfs_t* mik__rp2_fs_lfs(void);
/* The kv filesystem, which no POSIX path reaches, or nullptr before a successful mount. */
lfs_t* mik__rp2_fs_kv_lfs(void);
/* Sets errno from an lfs error and returns -1. */
int mik__rp2_fs_fail(int lfs_err);
