#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "mikrojs/app_store.h"
#include "mikrojs/device_store.h"
#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"

static const MIKDeviceStore* s_store = nullptr;

void MIK_SetDeviceStore(const MIKDeviceStore* store) { s_store = store; }

const MIKDeviceStore* mik__device_store(void) { return s_store; }

/* Paths under the store's fs_base. They share one heap block, rebuilt when the
 * base changes. Deploy names (PUT, KEEP, CHECKSUM) are relative to the app
 * dir: a PUT lands in the staging dir, which becomes the app dir on commit. */
static const char* FS_BASE = "";
static const char* DEPLOY_TMP = "";
static const char* APP_DIR = "";
static const char* CHECKSUMS_PATH = "";
/* Where DEPLOY_PUT(MIK_BUILD_UPLOAD, ...) streams a build archive: beside the
 * staging dir, not in it. Staged for boot install by MIK_CMD_DEPLOY_BUILD. */
static const char* BUILD_TGZ_PATH = "";
static char* s_paths = nullptr;

/* NULL when the paths are ready, else why they are not. */
static const char* init_paths() {
    const char* base = s_store ? s_store->fs_base : nullptr;
    if (!base) return "no app filesystem on this device";
    if (s_paths && strcmp(FS_BASE, base) == 0) return nullptr;

    static const char* const suffixes[] = {"", MIK_STAGING_DIR, MIK_APP_DIR,
                                           MIK_APP_DIR "/.checksums",
                                           MIK_BUILD_UPLOAD};
    const char** const slots[] = {&FS_BASE, &DEPLOY_TMP, &APP_DIR, &CHECKSUMS_PATH,
                                  &BUILD_TGZ_PATH};
    char* block = mik__join_paths(base, suffixes, sizeof(suffixes) / sizeof(suffixes[0]), slots);
    if (!block) return "out of memory";
    free(s_paths);
    s_paths = block;
    return nullptr;
}

static const char* firmware_hash() {
    return s_store && s_store->firmware_hash ? s_store->firmware_hash() : nullptr;
}

/* ── Checksums manifest ─────────────────────────────────────────── */

/*
 * Text format (sha256sum-style), one entry per line:
 *   <64-char hex hash>  <filename>\n
 * The device appends a "#firmware:<elf_sha256>" line after each deploy.
 * On load, if the firmware hash doesn't match, the manifest is discarded.
 */

static constexpr const char* FIRMWARE_PREFIX = "#firmware:";
static constexpr size_t FIRMWARE_PREFIX_LEN = 10;

struct ChecksumsManifest {
    char* data;
    size_t len;
};

static ChecksumsManifest load_checksums_manifest() {
    ChecksumsManifest m = {nullptr, 0};

    FILE* f = fopen(CHECKSUMS_PATH, "r");
    if (!f) return m;

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (size <= 0) {
        fclose(f);
        return m;
    }

    auto* buf = static_cast<char*>(malloc(size + 1));
    if (!buf) {
        fclose(f);
        return m;
    }

    size_t n = fread(buf, 1, size, f);
    fclose(f);
    buf[n] = '\0';

    /* Check firmware hash — if it doesn't match, discard the manifest */
    const char* fw_hash = firmware_hash();
    bool fw_match = fw_hash == nullptr;
    const char* p = buf;
    const char* end = buf + n;
    while (fw_hash && p < end) {
        const char* nl = static_cast<const char*>(memchr(p, '\n', end - p));
        size_t line_len = nl ? static_cast<size_t>(nl - p) : static_cast<size_t>(end - p);
        if (line_len > FIRMWARE_PREFIX_LEN &&
            memcmp(p, FIRMWARE_PREFIX, FIRMWARE_PREFIX_LEN) == 0) {
            const char* stored = p + FIRMWARE_PREFIX_LEN;
            size_t hash_len = line_len - FIRMWARE_PREFIX_LEN;
            if (hash_len == strlen(fw_hash) && memcmp(stored, fw_hash, hash_len) == 0) {
                fw_match = true;
            }
            break;
        }
        p = nl ? nl + 1 : end;
    }

    if (!fw_match) {
        free(buf);
        return m;
    }

    m.data = buf;
    m.len = n;
    return m;
}

/**
 * Append the current firmware hash to the checksums manifest so it can
 * be validated on next load.
 */
static void stamp_checksums_manifest() {
    const char* hash = firmware_hash();
    if (!hash) return;
    FILE* f = fopen(CHECKSUMS_PATH, "a");
    if (!f) return;
    fprintf(f, "%s%s\n", FIRMWARE_PREFIX, hash);
    fclose(f);
}

static void hash_to_hex(const uint8_t* hash, char* out) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hex[hash[i] >> 4];
        out[i * 2 + 1] = hex[hash[i] & 0x0f];
    }
    out[64] = '\0';
}

/**
 * Look up a filename in the text manifest. Returns true if the given
 * 32-byte hash matches the stored hex hash for that filename.
 */
static bool manifest_matches(const ChecksumsManifest& m, const char* name, uint16_t name_len,
                             const uint8_t* hash) {
    if (!m.data) return false;

    char hex[65];
    hash_to_hex(hash, hex);

    /* Scan lines: each is "<64 hex>  <filename>\n" */
    const char* p = m.data;
    const char* end = m.data + m.len;
    while (p < end) {
        const char* nl = static_cast<const char*>(memchr(p, '\n', end - p));
        size_t line_len = nl ? static_cast<size_t>(nl - p) : static_cast<size_t>(end - p);

        /* Line must be at least 64 (hash) + 2 ("  ") + 1 (filename) */
        if (line_len >= 67) {
            /* Compare hex hash (first 64 chars) */
            if (memcmp(p, hex, 64) == 0 && p[64] == ' ' && p[65] == ' ') {
                /* Compare filename */
                const char* fname = p + 66;
                size_t fname_len = line_len - 66;
                if (fname_len == name_len && memcmp(fname, name, name_len) == 0) {
                    return true;
                }
            }
        }

        p = nl ? nl + 1 : end;
    }
    return false;
}

/** Number of file entries in the manifest (the "#firmware:" line is not one). */
static uint16_t manifest_file_count(const ChecksumsManifest& m) {
    if (!m.data) return 0;

    uint16_t count = 0;
    const char* p = m.data;
    const char* end = m.data + m.len;
    while (p < end) {
        const char* nl = static_cast<const char*>(memchr(p, '\n', end - p));
        size_t line_len = nl ? static_cast<size_t>(nl - p) : static_cast<size_t>(end - p);
        if (line_len >= 67 && p[0] != '#' && count < UINT16_MAX) count++;
        p = nl ? nl + 1 : end;
    }
    return count;
}

/* ── Filesystem helpers ──────────────────────────────────────────── */

/* Deploy handlers run on the main task without returning to MIK_Loop, so
 * loops that touch flash per iteration feed the task watchdog themselves. */
static void feed_watchdog(void) {
    const MIKPlatform* platform = MIK_GetPlatform();
    if (platform->feed_watchdog) platform->feed_watchdog();
}

/* Create the directory that will hold `file_path`. errno is set on failure. */
static bool make_parent_dir(const char* file_path) {
    char dir_path[512];
    snprintf(dir_path, sizeof(dir_path), "%s", file_path);
    char* last_slash = strrchr(dir_path, '/');
    if (!last_slash || last_slash == dir_path) return true;
    *last_slash = '\0';
    return mik__mkdirs(dir_path);
}

/* Drop the staging dir and any build upload. What stays behind holds blocks
 * the next deploy needs. */
static void discard_staging(void) {
    unlink(BUILD_TGZ_PATH);
    if (mik__rmdir_recursive(DEPLOY_TMP)) return;
    MIK_GetPlatform()->log(MIK_LOG_WARN, "deploy", "could not remove the staging dir: %s",
                           strerror(errno));
}

/* Buffered bytes reach flash on flush and close, so a full filesystem can
 * first show up here. errno is set on failure. */
static bool close_file(FILE* f) {
    int err = 0;
    if (fflush(f) != 0) err = errno;
    if (fclose(f) != 0 && err == 0) err = errno;
    if (err == 0) return true;
    errno = err;
    return false;
}

static void send_errno(MIKReplTransport* transport, const char* step, int err) {
    char msg[128];
    snprintf(msg, sizeof(msg), "%s: %s", step, strerror(err));
    mik__proto_send_err(transport, msg);
}

static bool path_exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

/* ── File copy helper ────────────────────────────────────────────── */

/* Returns NULL on success, otherwise the step that failed, with errno set. */
static const char* copy_file(const char* src, const char* dst) {
    FILE* in = fopen(src, "r");
    if (!in) return "open source failed";

    FILE* out = fopen(dst, "w");
    if (!out) {
        int saved = errno;
        fclose(in);
        errno = saved;
        return "create file failed";
    }

    uint8_t buf[512];
    size_t n;
    const char* failed = nullptr;
    int saved_errno = 0;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        feed_watchdog();
        errno = 0;
        if (fwrite(buf, 1, n, out) != n) {
            saved_errno = errno ? errno : EIO;
            failed = "write failed";
            break;
        }
    }
    if (!failed && ferror(in)) {
        saved_errno = errno;
        failed = "read failed";
    }

    if (!close_file(out) && !failed) {
        saved_errno = errno;
        failed = "write failed";
    }
    fclose(in);
    if (failed) errno = saved_errno;
    return failed;
}

/* Stage a live file for the next commit. `name` is relative to the app dir, as
 * every deploy name is. Returns NULL on success, otherwise the step that
 * failed, with errno set. */
static const char* keep_file(const char* name) {
    char src_path[512], dst_path[512];
    snprintf(src_path, sizeof(src_path), "%s%s", APP_DIR, name);
    snprintf(dst_path, sizeof(dst_path), "%s%s", DEPLOY_TMP, name);
    if (!make_parent_dir(dst_path)) return "create directory failed";
    return copy_file(src_path, dst_path);
}

/* ── Deploy recovery ─────────────────────────────────────────────── */

/* Firmware before 0.24 kept the app in /app (removed only if it holds one),
 * staged in /.deploy-tmp and stashed in /.deploy-old. */
static void remove_legacy_app(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/app/package.json", FS_BASE);
    if (path_exists(path)) {
        snprintf(path, sizeof(path), "%s/app", FS_BASE);
        mik__rmdir_recursive(path);
    }
    snprintf(path, sizeof(path), "%s/.deploy-tmp", FS_BASE);
    mik__rmdir_recursive(path);
    snprintf(path, sizeof(path), "%s/.deploy-old", FS_BASE);
    mik__rmdir_recursive(path);
}

void MIK_DeployRecover(void) {
    if (const char* why = init_paths()) {
        const MIKPlatform* platform = MIK_GetPlatform();
        if (platform && platform->log) {
            platform->log(MIK_LOG_WARN, "deploy", "no deploy recovery: %s", why);
        }
        return;
    }
    mik__app_recover(FS_BASE);
    /* A build upload is moved away before DEPLOY_BUILD acks, so one left here
     * is from an upload that never finished. */
    unlink(BUILD_TGZ_PATH);

    /* Drop what firmware before 0.24 left, until the first deploy: after that
     * these are ordinary names an app may use. */
    if (!path_exists(APP_DIR)) remove_legacy_app();
}

/* ── Unified protocol deploy handler ────────────────────────────── */

/* Deploy state — persists across multiple deploy commands within one session.
 * Lazily initialized on the first deploy command. */
static bool s_deploy_active = false;
static bool s_deploy_erased = false;
static bool s_deploy_prev_paused = false;
static ChecksumsManifest s_deploy_manifest = {nullptr, 0};
static uint16_t s_deploy_manifest_files = 0;

/* In-progress streaming PUT. Set by CMD_DEPLOY_PUT (open file + record size),
 * appended to by CMD_DEPLOY_PUT_CHUNK, cleared when total_remaining hits zero
 * or when the deploy session is reset. f is non-null iff a PUT is currently
 * receiving body bytes. */
static FILE* s_put_file = nullptr;
static uint32_t s_put_remaining = 0;

/* Returns false, with errno set, when the staged file could not be closed. */
static bool put_close_and_clear() {
    bool ok = true;
    if (s_put_file) {
        ok = close_file(s_put_file);
        s_put_file = nullptr;
    }
    s_put_remaining = 0;
    return ok;
}

static void deploy_ensure_init() {
    if (s_deploy_active) return;
    s_deploy_active = true;
    s_deploy_erased = false;
    /* Freeze user code for the duration of the deploy: timers and loop
     * consumers stop firing between protocol commands so an app crash
     * (or a WiFi/HTTP callback touching the fs) can't race the file
     * swap. Microtasks still drain. Prior state is restored on cleanup
     * so a manual /pause sticks across a deploy. */
    s_deploy_prev_paused = mik__repl_is_paused();
    mik__repl_set_paused(true);
    discard_staging();
    s_deploy_manifest = load_checksums_manifest();
    s_deploy_manifest_files = manifest_file_count(s_deploy_manifest);
}

static void deploy_cleanup() {
    put_close_and_clear();
    if (s_deploy_manifest.data) {
        free(s_deploy_manifest.data);
        s_deploy_manifest = {nullptr, 0};
    }
    mik__repl_set_paused(s_deploy_prev_paused);
    s_deploy_active = false;
}

/**
 * Reset any in-flight deploy session. Called from the REPL protocol
 * session_end hook when the transport drops without a DONE/ABORT (e.g.
 * CLI killed mid-upload). Discards the staging dir so the next session
 * starts from a clean slate and restores the prior pause state.
 */
void MIK_DeploySessionReset(void) {
    if (!s_deploy_active) return;
    put_close_and_clear();
    discard_staging();
    deploy_cleanup();
}

/**
 * Handle a deploy command from the unified protocol loop.
 * The payload bytes have NOT been read yet — this handler reads them
 * directly from the transport, enabling streaming for large files.
 */
bool MIK_HandleDeployCommand(MIKReplTransport* transport, uint8_t cmd_type, uint32_t payload_len) {
    if (const char* why = init_paths()) {
        mik__proto_drain(transport, payload_len);
        mik__proto_send_err(transport, why);
        return true;
    }
    deploy_ensure_init();

    switch (cmd_type) {
        case MIK_CMD_DEPLOY_CHECKSUM: {
            /* Payload: u16le name_len | name | sha256[32] */
            uint8_t hdr[2];
            if (!mik__proto_read_exact(transport, hdr, 2)) return false;
            uint16_t name_len = hdr[0] | (hdr[1] << 8);

            char name[256];
            if (name_len >= sizeof(name)) {
                mik__proto_drain(transport, payload_len - 2);
                mik__proto_send_err(transport, "checksum filename too long");
                return true;
            }
            if (!mik__proto_read_exact(transport, name, name_len)) return false;

            uint8_t hash[32];
            if (!mik__proto_read_exact(transport, hash, 32)) return false;

            bool match = manifest_matches(s_deploy_manifest, name, name_len, hash);

            /* Verify the file is actually on disk. A stale manifest (e.g. after
             * a partial deploy or FS glitch) would otherwise trick the client
             * into sending KEEP for a file that no longer exists, and KEEP
             * would then fail. Report "no match" so the client re-PUTs it. */
            if (match) {
                char terminated[257];
                memcpy(terminated, name, name_len);
                terminated[name_len] = '\0';
                char src_path[512];
                snprintf(src_path, sizeof(src_path), "%s%s", APP_DIR, terminated);
                if (!path_exists(src_path)) match = false;
            }

            /* Payload: u8 match | u16le manifest file count. The count lets the
             * client see files this device holds that the build no longer has. */
            uint8_t result[3] = {static_cast<uint8_t>(match ? 0x01 : 0x00),
                                 static_cast<uint8_t>(s_deploy_manifest_files & 0xff),
                                 static_cast<uint8_t>(s_deploy_manifest_files >> 8)};
            mik__proto_send(transport, MIK_MSG_CHECKSUM_RESULT, result, sizeof(result));
            return true;
        }

        case MIK_CMD_DEPLOY_ERASE:
            mik__proto_drain(transport, payload_len);
            if (!mik__rmdir_recursive(APP_DIR)) {
                send_errno(transport, "remove app failed", errno);
                return true;
            }
            s_deploy_erased = true;
            mik__proto_send_ok(transport);
            return true;

        case MIK_CMD_DEPLOY_KEEP: {
            /* Payload: u16le name_len | name */
            uint8_t nl[2];
            if (!mik__proto_read_exact(transport, nl, 2)) return false;
            uint16_t name_len = nl[0] | (nl[1] << 8);

            char name[256];
            if (name_len >= sizeof(name)) {
                mik__proto_drain(transport, name_len);
                mik__proto_send_err(transport, "keep filename too long");
                return true;
            }
            if (!mik__proto_read_exact(transport, name, name_len)) return false;
            name[name_len] = '\0';

            const char* failed = keep_file(name);
            if (failed) {
                send_errno(transport, failed, errno);
            } else {
                mik__proto_send_ok(transport);
            }
            return true;
        }

        case MIK_CMD_DEPLOY_KEEP_MANY: {
            /* Payload: repeated u16le name_len | name. Each file is staged as
             * KEEP stages it. The first failure ends the batch: the rest of
             * the payload is dropped and the error names the file. */
            uint32_t consumed = 0;
            while (consumed < payload_len) {
                if (payload_len - consumed < 2) {
                    mik__proto_drain(transport, payload_len - consumed);
                    mik__proto_send_err(transport, "keep list truncated");
                    return true;
                }
                uint8_t nl[2];
                if (!mik__proto_read_exact(transport, nl, 2)) return false;
                consumed += 2;
                uint16_t name_len = nl[0] | (nl[1] << 8);

                char name[256];
                if (name_len >= sizeof(name) || name_len > payload_len - consumed) {
                    mik__proto_drain(transport, payload_len - consumed);
                    mik__proto_send_err(transport, "keep filename too long");
                    return true;
                }
                if (!mik__proto_read_exact(transport, name, name_len)) return false;
                consumed += name_len;
                name[name_len] = '\0';

                const char* failed = keep_file(name);
                if (failed) {
                    int err = errno;
                    mik__proto_drain(transport, payload_len - consumed);
                    char msg[384];
                    snprintf(msg, sizeof(msg), "%s: %s: %s", name, failed, strerror(err));
                    mik__proto_send_err(transport, msg);
                    return true;
                }
            }
            mik__proto_send_ok(transport);
            return true;
        }

        case MIK_CMD_DEPLOY_CHECKSUM_LIST: {
            /* Reply: u16le file_count | the manifest lines whose file is on
             * disk, so the host never KEEPs a file a stale manifest still
             * names (see CHECKSUM). file_count counts every manifest entry. */
            mik__proto_drain(transport, payload_len);
            const ChecksumsManifest& m = s_deploy_manifest;
            auto* reply = static_cast<uint8_t*>(malloc(2 + m.len));
            if (!reply) {
                mik__proto_send_err(transport, "out of memory");
                return true;
            }
            reply[0] = static_cast<uint8_t>(s_deploy_manifest_files & 0xff);
            reply[1] = static_cast<uint8_t>(s_deploy_manifest_files >> 8);
            size_t out = 2;
            if (m.data) {
                const char* p = m.data;
                const char* end = m.data + m.len;
                while (p < end) {
                    const char* nl = static_cast<const char*>(memchr(p, '\n', end - p));
                    const char* next = nl ? nl + 1 : end;
                    size_t entry_len = static_cast<size_t>((nl ? nl : end) - p);
                    /* "<64 hex>  <name>", the name no longer than KEEP accepts. */
                    if (entry_len >= 67 && entry_len < 66 + 256 && p[0] != '#') {
                        char path[512];
                        snprintf(path, sizeof(path), "%s%.*s", APP_DIR,
                                 static_cast<int>(entry_len - 66), p + 66);
                        feed_watchdog();
                        if (path_exists(path)) {
                            size_t line_len = static_cast<size_t>(next - p);
                            memcpy(reply + out, p, line_len);
                            out += line_len;
                        }
                    }
                    p = next;
                }
            }
            mik__proto_send(transport, MIK_MSG_OK, reply, out);
            free(reply);
            return true;
        }

        case MIK_CMD_DEPLOY_PUT: {
            /* Begin a streaming PUT.
             * Payload: u16le name_len | name | u32le total_size
             * Opens the staged file, records the expected body size, and
             * replies OK. The body itself arrives in subsequent
             * CMD_DEPLOY_PUT_CHUNK frames. */
            put_close_and_clear();

            if (payload_len < 2 + 4) {
                mik__proto_drain(transport, payload_len);
                mik__proto_send_err(transport, "put header too short");
                return true;
            }

            uint8_t nl[2];
            if (!mik__proto_read_exact(transport, nl, 2)) return false;
            uint16_t name_len = nl[0] | (nl[1] << 8);

            if (name_len >= 256 || (uint32_t)name_len + 6 > payload_len) {
                mik__proto_drain(transport, payload_len - 2);
                mik__proto_send_err(transport, "put filename too long");
                return true;
            }

            char name[256];
            if (!mik__proto_read_exact(transport, name, name_len)) return false;
            name[name_len] = '\0';

            uint8_t sz[4];
            if (!mik__proto_read_exact(transport, sz, 4)) return false;
            uint32_t total_size = (uint32_t)sz[0] | ((uint32_t)sz[1] << 8) |
                                  ((uint32_t)sz[2] << 16) | ((uint32_t)sz[3] << 24);

            /* Drain any trailing bytes the host accidentally tacked on
             * (defensive — the wire format is fixed-size after the name). */
            uint32_t consumed = 2 + name_len + 4;
            if (payload_len > consumed) {
                mik__proto_drain(transport, payload_len - consumed);
            }

            char full_path[512];
            if (strcmp(name, MIK_BUILD_UPLOAD) == 0) {
                snprintf(full_path, sizeof(full_path), "%s", BUILD_TGZ_PATH);
            } else {
                snprintf(full_path, sizeof(full_path), "%s%s", DEPLOY_TMP, name);
            }

            if (!make_parent_dir(full_path)) {
                send_errno(transport, "create directory failed", errno);
                return true;
            }

            FILE* f = fopen(full_path, "w");
            if (!f) {
                send_errno(transport, "create file failed", errno);
                return true;
            }

            if (total_size == 0) {
                /* Empty file: nothing to chunk, close now. */
                if (!close_file(f)) {
                    send_errno(transport, "write failed", errno);
                    return true;
                }
            } else {
                s_put_file = f;
                s_put_remaining = total_size;
            }
            mik__proto_send_ok(transport);
            return true;
        }

        case MIK_CMD_DEPLOY_PUT_CHUNK: {
            /* Append payload bytes to the file opened by the preceding PUT.
             * Streams in a small fixed buffer — never holds the chunk in
             * full, regardless of chunk size. Closes the file and clears
             * state when total_remaining reaches zero. */
            if (!s_put_file) {
                mik__proto_drain(transport, payload_len);
                mik__proto_send_err(transport, "put chunk without active put");
                return true;
            }
            if (payload_len > s_put_remaining) {
                mik__proto_drain(transport, payload_len);
                put_close_and_clear();
                mik__proto_send_err(transport, "put chunk overruns declared size");
                return true;
            }

            uint8_t buf[512];
            uint32_t remaining = payload_len;
            int write_errno = 0;
            while (remaining > 0) {
                uint32_t chunk = remaining > sizeof(buf) ? sizeof(buf) : remaining;
                if (!mik__proto_read_exact(transport, buf, chunk)) return false;
                feed_watchdog();
                /* The transport read above may have left its own errno. */
                errno = 0;
                if (fwrite(buf, 1, chunk, s_put_file) != chunk) {
                    /* Write failure: keep the protocol in sync by draining
                     * the rest of this chunk's bytes, then abort the PUT. */
                    write_errno = errno ? errno : EIO;
                    remaining -= chunk;
                    if (remaining > 0) mik__proto_drain(transport, remaining);
                    break;
                }
                remaining -= chunk;
                s_put_remaining -= chunk;
            }

            if (write_errno) {
                put_close_and_clear();
                send_errno(transport, "write failed", write_errno);
                return true;
            }

            if (s_put_remaining == 0 && !put_close_and_clear()) {
                send_errno(transport, "write failed", errno);
                return true;
            }
            mik__proto_send_ok(transport);
            return true;
        }

        case MIK_CMD_DEPLOY_DONE: {
            mik__proto_drain(transport, payload_len);

            /* Guard against a CLI bug where DONE arrives mid-stream: the
             * half-written file would otherwise be promoted into APP_DIR.
             * Drop the in-flight file, nuke staging, and surface the error
             * to the host so the caller sees a real failure. */
            if (s_put_file) {
                put_close_and_clear();
                discard_staging();
                mik__proto_send_err(transport, "deploy done while put in progress");
                deploy_cleanup();
                return true;
            }

            /* Atomic swap: staging dir → app dir */
            MIKAppCommitResult commit = mik__app_commit(FS_BASE, s_deploy_erased);
            if (commit == MIK_APP_COMMIT_STASH_FAILED) {
                mik__proto_send_err(transport, "rename app to old failed");
                deploy_cleanup();
                return true;
            }
            if (commit == MIK_APP_COMMIT_SWAP_FAILED) {
                mik__proto_send_err(transport, "rename staged to app failed");
                deploy_cleanup();
                return true;
            }

            stamp_checksums_manifest();
            mik__proto_send_ok(transport);
            deploy_cleanup();
            return true;
        }

        case MIK_CMD_DEPLOY_BUILD: {
            /* Stage a streamed .tgz for install at the next boot. The install
             * runs from the boot reconcile on a clean heap; installing here
             * with the app live needs a 32 KB contiguous inflate window a
             * fragmented heap cannot provide. The checksum is verified now so
             * a corrupt upload still fails synchronously. The build was
             * streamed via PUT(MIK_BUILD_UPLOAD) + chunks into BUILD_TGZ_PATH.
             * Payload: u16le checksum_len | checksum. */
            if (payload_len < 2) {
                mik__proto_drain(transport, payload_len);
                mik__proto_send_err(transport, "build header too short");
                deploy_cleanup();
                return true;
            }
            uint8_t cl[2];
            if (!mik__proto_read_exact(transport, cl, 2)) return false;
            uint16_t chk_len = cl[0] | (cl[1] << 8);

            char checksum[96];
            if (chk_len >= sizeof(checksum) || (uint32_t)chk_len + 2 > payload_len) {
                mik__proto_drain(transport, payload_len - 2);
                mik__proto_send_err(transport, "build checksum too long");
                deploy_cleanup();
                return true;
            }
            if (!mik__proto_read_exact(transport, checksum, chk_len)) return false;
            checksum[chk_len] = '\0';
            uint32_t consumed = 2 + (uint32_t)chk_len;
            if (payload_len > consumed) mik__proto_drain(transport, payload_len - consumed);

            /* Flush the staged .tgz to disk before staging verifies it. */
            put_close_and_clear();

            const char* err = nullptr;
            if (!s_store || !s_store->stage_build) {
                mik__proto_send_err(transport, "builds are not supported on this device");
            } else if (s_store->stage_build(BUILD_TGZ_PATH, checksum, &err)) {
                mik__proto_send_ok(transport);
            } else {
                mik__proto_send_err(transport, err ? err : "build stage failed");
            }
            deploy_cleanup();
            return true;
        }

        case MIK_CMD_DEPLOY_ABORT:
            mik__proto_drain(transport, payload_len);
            put_close_and_clear();
            discard_staging();
            mik__proto_send_ok(transport);
            deploy_cleanup();
            return true;

        default:
            mik__proto_drain(transport, payload_len);
            return false;
    }
}
