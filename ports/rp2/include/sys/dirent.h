/* The bare-metal newlib has no <sys/dirent.h>. These are the types its
 * <dirent.h> needs; fs/rp2_fs_posix.cpp implements the functions. */
#pragma once

#include <sys/types.h>

#define DT_UNKNOWN 0
#define DT_REG 1
#define DT_DIR 2

struct dirent {
    unsigned char d_type;
    char d_name[256];
};

typedef struct DIR DIR;
