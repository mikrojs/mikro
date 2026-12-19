/* LittleFS block device over the XIP flash, the app and kv mounts, and the lfs lock. */

#include "rp2_fs.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "FreeRTOS.h"
#include "hardware/flash.h"
#include "pico/flash.h"
#include "rp2_fs_internal.h"
#include "semphr.h"

static_assert(MIK_RP2_FS_BLOCK_SIZE == FLASH_SECTOR_SIZE);
static_assert(MIK_RP2_FS_OFFSET % MIK_RP2_FS_BLOCK_SIZE == 0);
static_assert(MIK_RP2_FS_SIZE % MIK_RP2_FS_BLOCK_SIZE == 0);
static_assert(MIK_RP2_KV_OFFSET % MIK_RP2_FS_BLOCK_SIZE == 0);
static_assert(MIK_RP2_KV_SIZE % MIK_RP2_FS_BLOCK_SIZE == 0);
static_assert(MIK_RP2_FS_OFFSET + MIK_RP2_FS_SIZE <= MIK_RP2_KV_OFFSET);
static_assert(MIK_RP2_KV_OFFSET + MIK_RP2_KV_SIZE <=
              PICO_FLASH_SIZE_BYTES - MIK_RP2_FLASH_RESERVED);

/* Linker symbol: the end of the firmware image in flash. */
extern "C" char __flash_binary_end;

static constexpr lfs_size_t kCacheSize = FLASH_PAGE_SIZE;
static constexpr lfs_size_t kLookaheadSize = 48;
/* Unused while PICO_FLASH_ASSUME_CORE1_SAFE makes flash_safe_execute IRQ-only. */
static constexpr uint32_t kFlashTimeoutMs = 1000;

static lfs_t lfs;
static bool mounted;
static uint8_t read_buffer[kCacheSize];
static uint8_t prog_buffer[kCacheSize];
static uint8_t lookahead_buffer[kLookaheadSize];

static lfs_t kv_lfs;
static bool kv_mounted;
static uint8_t kv_read_buffer[kCacheSize];
static uint8_t kv_prog_buffer[kCacheSize];
static uint8_t kv_lookahead_buffer[kLookaheadSize];

/* ── FreeRTOS: the lfs lock (LFS_THREADSAFE) ──────────────────────── */

/* One lock for both instances, so no two flash operations ever overlap. */
static StaticSemaphore_t lfs_mutex_storage;
static SemaphoreHandle_t lfs_mutex;

static int bd_lock(const struct lfs_config* cfg) {
    (void)cfg;
    return xSemaphoreTake(lfs_mutex, portMAX_DELAY) == pdTRUE ? LFS_ERR_OK : LFS_ERR_IO;
}

static int bd_unlock(const struct lfs_config* cfg) {
    (void)cfg;
    xSemaphoreGive(lfs_mutex);
    return LFS_ERR_OK;
}

/* ── Block device ─────────────────────────────────────────────────── */

/* The region's offset in flash, kept in lfs_config.context. */
static uint32_t region(const struct lfs_config* cfg) {
    return *static_cast<const uint32_t*>(cfg->context);
}

struct MIKRp2FlashOp {
    uint32_t offset;
    const uint8_t* data; /* nullptr erases */
    size_t size;
};

static void flash_op(void* param) {
    const MIKRp2FlashOp* op = static_cast<const MIKRp2FlashOp*>(param);
    if (op->data) {
        flash_range_program(op->offset, op->data, op->size);
    } else {
        flash_range_erase(op->offset, op->size);
    }
}

static int flash_execute(MIKRp2FlashOp op) {
    return flash_safe_execute(flash_op, &op, kFlashTimeoutMs) == PICO_OK ? LFS_ERR_OK
                                                                         : LFS_ERR_IO;
}

static int bd_read(const struct lfs_config* cfg, lfs_block_t block, lfs_off_t off, void* buffer,
                   lfs_size_t size) {
    const uintptr_t addr = XIP_BASE + region(cfg) + block * cfg->block_size + off;
    memcpy(buffer, reinterpret_cast<const void*>(addr), size);
    return LFS_ERR_OK;
}

/* lfs always programs from its own caches, so `buffer` is in RAM. */
static int bd_prog(const struct lfs_config* cfg, lfs_block_t block, lfs_off_t off,
                   const void* buffer, lfs_size_t size) {
    return flash_execute({region(cfg) + block * cfg->block_size + off,
                          static_cast<const uint8_t*>(buffer), size});
}

static int bd_erase(const struct lfs_config* cfg, lfs_block_t block) {
    return flash_execute({region(cfg) + block * cfg->block_size, nullptr, cfg->block_size});
}

static int bd_sync(const struct lfs_config* cfg) {
    (void)cfg;
    return LFS_ERR_OK;
}

static const uint32_t fs_offset = MIK_RP2_FS_OFFSET;
static const uint32_t kv_offset = MIK_RP2_KV_OFFSET;

static const struct lfs_config lfs_cfg = {
    .context = const_cast<uint32_t*>(&fs_offset),
    .read = bd_read,
    .prog = bd_prog,
    .erase = bd_erase,
    .sync = bd_sync,
    .lock = bd_lock,
    .unlock = bd_unlock,
    .read_size = 1,
    .prog_size = FLASH_PAGE_SIZE,
    .block_size = MIK_RP2_FS_BLOCK_SIZE,
    .block_count = MIK_RP2_FS_SIZE / MIK_RP2_FS_BLOCK_SIZE,
    .block_cycles = 500,
    .cache_size = kCacheSize,
    .lookahead_size = kLookaheadSize,
    .read_buffer = read_buffer,
    .prog_buffer = prog_buffer,
    .lookahead_buffer = lookahead_buffer,
};

static const struct lfs_config kv_cfg = {
    .context = const_cast<uint32_t*>(&kv_offset),
    .read = bd_read,
    .prog = bd_prog,
    .erase = bd_erase,
    .sync = bd_sync,
    .lock = bd_lock,
    .unlock = bd_unlock,
    .read_size = 1,
    .prog_size = FLASH_PAGE_SIZE,
    .block_size = MIK_RP2_FS_BLOCK_SIZE,
    .block_count = MIK_RP2_KV_SIZE / MIK_RP2_FS_BLOCK_SIZE,
    .block_cycles = 500,
    .cache_size = kCacheSize,
    .lookahead_size = kLookaheadSize,
    .read_buffer = kv_read_buffer,
    .prog_buffer = kv_prog_buffer,
    .lookahead_buffer = kv_lookahead_buffer,
};

/* Formats the instance's own region when it holds no filesystem. */
static int mount_or_format(lfs_t* fs, const struct lfs_config* cfg) {
    if (!lfs_mutex) {
        lfs_mutex = xSemaphoreCreateMutexStatic(&lfs_mutex_storage);
    }
    int err = lfs_mount(fs, cfg);
    if (err < 0) {
        err = lfs_format(fs, cfg);
        if (err == LFS_ERR_OK) {
            err = lfs_mount(fs, cfg);
        }
    }
    return err;
}

/* ── Public API ───────────────────────────────────────────────────── */

int mik__rp2_fs_mount(void) {
    const uintptr_t image_end = reinterpret_cast<uintptr_t>(&__flash_binary_end) - XIP_BASE;
    if (image_end > MIK_RP2_FS_OFFSET) {
        printf("[fs] firmware ends at 0x%x, inside the filesystem at 0x%x\n",
               static_cast<unsigned>(image_end), static_cast<unsigned>(MIK_RP2_FS_OFFSET));
        return LFS_ERR_INVAL;
    }
    const int err = mount_or_format(&lfs, &lfs_cfg);
    mounted = err == LFS_ERR_OK;
    return err;
}

int mik__rp2_fs_mount_kv(void) {
    const int err = mount_or_format(&kv_lfs, &kv_cfg);
    kv_mounted = err == LFS_ERR_OK;
    return err;
}

bool mik__rp2_fs_info(size_t* total, size_t* used) {
    if (!mounted) {
        return false;
    }
    const lfs_ssize_t blocks = lfs_fs_size(&lfs);
    if (blocks < 0) {
        return false;
    }
    *total = MIK_RP2_FS_SIZE;
    *used = static_cast<size_t>(blocks) * MIK_RP2_FS_BLOCK_SIZE;
    return true;
}

lfs_t* mik__rp2_fs_lfs(void) {
    return mounted ? &lfs : nullptr;
}

lfs_t* mik__rp2_fs_kv_lfs(void) {
    return kv_mounted ? &kv_lfs : nullptr;
}
