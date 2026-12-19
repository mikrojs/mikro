/* File logging: the ESP32's mik_logfile.cpp on RP2. Differences: every console
 * byte already goes through the protocol, so there is no raw console tap; the
 * platform log hook stands in for the esp_log vprintf tap; and because an app
 * restart does not reset the chip, each session opens and closes the log. */

#include "rp2_boot.h"

#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "FreeRTOS.h"
#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "semphr.h"

static const char* TAG = "mik_logfile";

/* Log buffers (~1.7 KiB), heap-allocated while logging is on so sessions
 * without a configured log file don't carry them. */
struct MIKLogBufs {
    char line[512];      /* current line being assembled */
    char stdio[1024];    /* setvbuf target for the FILE* */
    char path_main[96];  /* "<dir>/log.txt"   */
    char path_rot[100];  /* "<dir>/log.txt.1" */
};
static MIKLogBufs* s_bufs = nullptr;
/* Created once and kept: another task's log call may be waiting on it. */
static SemaphoreHandle_t s_mtx = nullptr;
static FILE* s_file = nullptr;
static size_t s_file_size = 0;
static size_t s_line_pos = 0;
static bool s_line_has_ts = false;
static uint32_t s_max_size = 0;
static MIKLogFlush s_flush_policy = MIK_LOG_FLUSH_ERROR;

/* Time threshold for treating the RTC as wall-clock-set (Jan 1 2020). */
static const time_t WALL_CLOCK_THRESHOLD = 1577836800;

static int format_timestamp(char* buf, size_t buf_size) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    if (tv.tv_sec > WALL_CLOCK_THRESHOLD) {
        struct tm tm;
        gmtime_r(&tv.tv_sec, &tm);
        return snprintf(buf, buf_size, "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ ",
                        tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min,
                        tm.tm_sec, (long)(tv.tv_usec / 1000));
    }
    int64_t us = MIK_GetPlatform()->get_boot_us();
    int64_t s = us / 1000000;
    int64_t ms = (us / 1000) % 1000;
    return snprintf(buf, buf_size, "[+%lld.%03llds] ", (long long)s, (long long)ms);
}

/* Recognize lines that should trigger an immediate fflush under flush='error':
 * the "[ERROR]" / "[WARN]" prefix mik_logfile_log writes. False negatives just
 * delay the flush; they don't lose data. */
static bool line_is_error_level(const char* line, size_t len) {
    if (len >= 7 && memcmp(line, "[ERROR]", 7) == 0) return true;
    if (len >= 6 && memcmp(line, "[WARN]", 6) == 0) return true;
    return false;
}

/* Caller holds s_mtx. fflush only moves the stdio buffer into the file; on
 * LittleFS the bytes stay in the file handle's cache until fsync commits them. */
static void flush_to_flash() {
    fflush(s_file);
    fsync(fileno(s_file));
}

/* Caller holds s_mtx. */
static void rotate_if_needed() {
    if (s_file_size < s_max_size) return;
    fclose(s_file);
    s_file = nullptr;
    unlink(s_bufs->path_rot);
    rename(s_bufs->path_main, s_bufs->path_rot);
    s_file = fopen(s_bufs->path_main, "a");
    if (s_file) {
        setvbuf(s_file, s_bufs->stdio, _IOFBF, sizeof(s_bufs->stdio));
        s_file_size = 0;
    }
}

/* Caller holds s_mtx. */
static void emit_line() {
    if (s_line_pos == 0) return;
    if (!s_file) {
        s_line_pos = 0;
        s_line_has_ts = false;
        return;
    }
    size_t n = fwrite(s_bufs->line, 1, s_line_pos, s_file);
    s_file_size += n;
    bool is_err = line_is_error_level(s_bufs->line, s_line_pos);
    if (s_flush_policy == MIK_LOG_FLUSH_LINE ||
        (s_flush_policy == MIK_LOG_FLUSH_ERROR && is_err)) {
        flush_to_flash();
    }
    rotate_if_needed();
    s_line_pos = 0;
    s_line_has_ts = false;
}

/* Caller holds s_mtx. */
static void append_byte(uint8_t c) {
    if (!s_line_has_ts) {
        int n = format_timestamp(s_bufs->line, sizeof(s_bufs->line) - 1);
        if (n < 0 || (size_t)n >= sizeof(s_bufs->line) - 1) n = 0;
        s_line_pos = (size_t)n;
        s_line_has_ts = true;
    }
    if (s_line_pos < sizeof(s_bufs->line) - 1) {
        s_bufs->line[s_line_pos++] = (char)c;
    }
    if (c == '\n' || s_line_pos >= sizeof(s_bufs->line) - 1) {
        if (s_line_pos == 0 || s_bufs->line[s_line_pos - 1] != '\n') {
            s_bufs->line[s_line_pos++] = '\n';
        }
        emit_line();
    }
}

/* Fired by mik__repl_proto_send_output before TLV framing. Gives us the
 * un-wrapped body bytes plus the message type, so console.error etc.
 * forces an immediate flush without relying on prefix pattern matching. */
static void log_emit_tap(uint8_t msg_type, const void* data, size_t len) {
    if (!s_mtx) return;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
    if (s_bufs) {
        const uint8_t* p = (const uint8_t*)data;
        for (size_t i = 0; i < len; i++) append_byte(p[i]);
        /* Ensure the line is closed even if the body lacks a trailing newline
         * (mik__repl_proto_send_output is called once per logical message). */
        if (s_line_pos > 0 && s_bufs->line[s_line_pos - 1] != '\n') {
            append_byte((uint8_t)'\n');
        }
        if (s_file && (msg_type == MIK_MSG_ERROR || msg_type == MIK_MSG_WARN ||
                       msg_type == MIK_MSG_EVAL_ERROR)) {
            flush_to_flash();
        }
    }
    xSemaphoreGive(s_mtx);
}

void mik_logfile_log(const char* line, size_t len) {
    if (!s_mtx || !s_bufs) return;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_bufs) {
            for (size_t i = 0; i < len; i++) append_byte((uint8_t)line[i]);
            append_byte((uint8_t)'\n');
        }
        xSemaphoreGive(s_mtx);
    }
}

void mik_logfile_init(const MIKConfig* config) {
    const MIKPlatform* platform = MIK_GetPlatform();
    if (!config || config->log_dir[0] == '\0') return;
    if (s_file) return;

    /* Ensure the directory exists. mkdir errors when it already exists,
     * which is fine. */
    mkdir(config->log_dir, 0775);

    if (!s_mtx) {
        s_mtx = xSemaphoreCreateMutex();
        if (!s_mtx) return;
    }
    MIKLogBufs* bufs = static_cast<MIKLogBufs*>(calloc(1, sizeof(MIKLogBufs)));
    if (!bufs) return;

    if ((size_t)snprintf(bufs->path_main, sizeof(bufs->path_main), "%s/log.txt",
                         config->log_dir) >= sizeof(bufs->path_main)) {
        platform->log(MIK_LOG_WARN, TAG, "log dir path too long");
        free(bufs);
        return;
    }
    snprintf(bufs->path_rot, sizeof(bufs->path_rot), "%s.1", bufs->path_main);

    FILE* file = fopen(bufs->path_main, "a");
    if (!file) {
        platform->log(MIK_LOG_WARN, TAG, "Could not open log file");
        free(bufs);
        return;
    }
    setvbuf(file, bufs->stdio, _IOFBF, sizeof(bufs->stdio));
    fseek(file, 0, SEEK_END);
    long pos = ftell(file);

    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_bufs = bufs;
    s_file = file;
    s_file_size = pos > 0 ? (size_t)pos : 0;
    s_max_size = config->log_max_size;
    s_flush_policy = config->log_flush;
    s_line_pos = 0;
    s_line_has_ts = false;
    xSemaphoreGive(s_mtx);

    mik__set_log_emit_tap(log_emit_tap);

    platform->log(MIK_LOG_INFO, TAG, "File log enabled (size=%u, max=%u)",
                  (unsigned)s_file_size, (unsigned)s_max_size);
}

void mik_logfile_suspend(void) {
    if (!s_mtx) return;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) != pdTRUE) return;
    if (s_file) {
        fflush(s_file);
        fclose(s_file);
        s_file = nullptr;
    }
    xSemaphoreGive(s_mtx);
}

void mik_logfile_resume(void) {
    if (!s_mtx) return;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) != pdTRUE) return;
    if (s_bufs && !s_file) {
        s_file = fopen(s_bufs->path_main, "a");
        if (s_file) {
            setvbuf(s_file, s_bufs->stdio, _IOFBF, sizeof(s_bufs->stdio));
            fseek(s_file, 0, SEEK_END);
            long pos = ftell(s_file);
            s_file_size = pos > 0 ? (size_t)pos : 0;
        }
    }
    xSemaphoreGive(s_mtx);
}

void mik_logfile_reset(void) {
    if (!s_mtx) return;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) != pdTRUE) return;
    if (!s_bufs) {
        xSemaphoreGive(s_mtx);
        return;
    }
    if (s_file) {
        fclose(s_file);
        s_file = nullptr;
    }
    unlink(s_bufs->path_main);
    unlink(s_bufs->path_rot);
    /* Reopen the same path: unlinked, so this starts a fresh empty file. */
    s_file = fopen(s_bufs->path_main, "a");
    if (s_file) {
        setvbuf(s_file, s_bufs->stdio, _IOFBF, sizeof(s_bufs->stdio));
        s_file_size = 0;
    }
    /* Drop any half-assembled line so a stale prefix doesn't bleed into
     * the fresh file. */
    s_line_pos = 0;
    s_line_has_ts = false;
    xSemaphoreGive(s_mtx);
}

void mik_logfile_close(void) {
    if (!s_mtx) return;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) != pdTRUE) return;
    mik__set_log_emit_tap(nullptr);
    if (s_bufs && s_line_pos > 0) {
        if (s_bufs->line[s_line_pos - 1] != '\n' && s_line_pos < sizeof(s_bufs->line)) {
            s_bufs->line[s_line_pos++] = '\n';
        }
        if (s_file) fwrite(s_bufs->line, 1, s_line_pos, s_file);
        s_line_pos = 0;
    }
    if (s_file) {
        fflush(s_file);
        fclose(s_file);
        s_file = nullptr;
    }
    free(s_bufs);
    s_bufs = nullptr;
    s_file_size = 0;
    s_line_has_ts = false;
    xSemaphoreGive(s_mtx);
}
