/* LittleFS on the on-board flash, reached through libc (fopen, stat, opendir). */
#pragma once

#include <stdbool.h>
#include <stddef.h>

/* Flash layout of the 4 MB Pico 2 / Pico 2 W, as offsets from flash start:
 *   0x000000  firmware
 *   0x280000  app LittleFS (/appfs), 1392 KB
 *   0x3DC000  kv LittleFS, 128 KB: kv, env, device name and OTA state, the
 *             NVS of ESP32. No path reaches it, so file pulls, deploys and
 *             erase-all leave it alone.
 *   0x3FC000  untouched 16 KB (SDK Bluetooth bank, last sector for RP2350-E10)
 * MIK_RP2_KV_OFFSET is fixed: moving it loses the kv data of flashed boards. */
/* fs/fs_limit.ld checks the image against the same offset. */
#define MIK_RP2_FS_OFFSET 0x280000u
#define MIK_RP2_FS_SIZE 0x15C000u
#define MIK_RP2_KV_OFFSET 0x3DC000u
#define MIK_RP2_KV_SIZE 0x20000u
/* Left to the SDK Bluetooth bank and erratum RP2350-E10. */
#define MIK_RP2_FLASH_RESERVED 0x4000u

/* One LittleFS block is one flash erase sector. */
#define MIK_RP2_FS_BLOCK_SIZE 4096u

/* Paths under this prefix are on LittleFS; any other path gets ENOENT. */
#define MIK_RP2_FS_MOUNT "/appfs"

#ifdef __cplusplus
extern "C" {
#endif

/* Mounts, formatting first if the flash holds no filesystem. Returns 0 or a
 * negative lfs error. Call from a task: it creates and takes a FreeRTOS mutex. */
int mik__rp2_fs_mount(void);

/* Mounts the kv region the same way. Neither mount formats the other region. */
int mik__rp2_fs_mount_kv(void);

/* Sizes in bytes. False when not mounted. */
bool mik__rp2_fs_info(size_t* total, size_t* used);

#ifdef __cplusplus
}
#endif
