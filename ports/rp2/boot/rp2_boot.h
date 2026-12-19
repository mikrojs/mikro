/* Bootstrap pieces the ESP32 keeps beside MIK_Main: the recovery window
 * (mik_recovery.cpp), the file log (mik_logfile.cpp), file pull
 * (mik_fs_get.cpp) and the watchdog. Staged installs are the portable OTA
 * core's (mikrojs/ota.h). */
#pragma once

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

#include "mikrojs/mikrojs.h"
#include "mikrojs/private.h"

/* Hardware watchdog (platform_rp2.cpp): resets the chip when the JS task goes
 * this long without a feed, like CONFIG_ESP_TASK_WDT_TIMEOUT_S on ESP32. Start
 * once, after the mount; the platform's feed_watchdog and yield hooks feed it. */
#define MIK_RP2_WATCHDOG_TIMEOUT_S 60
void mik__rp2_watchdog_start(void);

/* Log hook (platform_rp2.cpp): lines below `level` are dropped (default warn).
 * In protocol mode only the bound task, which sends the frames, prints them
 * on the device console; every line still goes to UART0 and the file log. */
void mik__rp2_set_log_level(int level);
void mik__rp2_bind_log_task(void);

/* Recovery window (rp2_recovery.cpp). True: skip the app (safe mode). */
bool mik__rp2_check_recovery(int timeout_ms);

/* File log (rp2_logfile.cpp). Open per session after the config loads, close
 * at session end. No-op when MIKConfig.log_dir is empty. */
void mik_logfile_init(const MIKConfig* config);
void mik_logfile_close(void);
/* Release/restore the FILE* so the host can read the file (MIK_CMD_FS_GET). */
void mik_logfile_suspend(void);
void mik_logfile_resume(void);
/* Delete log.txt and log.txt.1 and start a fresh log.txt (MIK_CMD_LOG_RESET). */
void mik_logfile_reset(void);
/* Append a formatted platform log line, without its newline, to the file. */
void mik_logfile_log(const char* line, size_t len);

/* MIK_CMD_FS_GET (rp2_fs_get.cpp). Reads its own payload. */
bool mik__handle_fs_get(MIKReplTransport* transport, uint32_t payload_len);
