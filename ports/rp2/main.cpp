/* Firmware bootstrap: mount the filesystem, create the runtime, run the app
 * and serve the device protocol over USB. Mirrors MIK_Main on ESP32. */

#include "mikrojs/app_store.h"
#include "mikrojs/mikrojs.h"
#include "mikrojs/platform.h"
#include "mikrojs/private.h"
#include "mikrojs/utils.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <unistd.h>

#include "FreeRTOS.h"
#include "boot/rp2_boot.h"
#include "pico/stdlib.h"
#include "rp2_cdc.h"
#include "rp2_device_store.h"
#include "rp2_fs.h"
#include "rp2_identity.h"
#include "rp2_sleep.h"
#include "task.h"

/* Static so the stack never competes with the JS heap. ESP32 runs the same
 * code on a 24 KB main task. */
static constexpr size_t kJsStackSize = 48 * 1024;
static StackType_t js_stack[kJsStackSize / sizeof(StackType_t)];
static StaticTask_t js_tcb;

/* The runtime's cold start takes about 85 KB; below this it cannot start. */
static constexpr size_t kMinJsHeap = 96 * 1024;

/* The JS blocking watchdog interrupts (with a stack trace) before the hardware
 * watchdog resets the chip. The margin covers unwinding and printing the trace. */
static constexpr int kWatchdogMarginS = 5;
static_assert(MIK_WATCHDOG_BLOCKING_DEFAULT_MS / 1000 + kWatchdogMarginS <
                  MIK_RP2_WATCHDOG_TIMEOUT_S,
              "watchdog.blocking default must fire before the hardware watchdog");

/* How long test mode waits for the host's hello before running without it. */
static constexpr int kHelloWaitMs = 5000;

/* Set when the host asked for the restart that ends this session, so the next
 * one knows the host is reconnecting. */
static bool s_host_restart = false;
static int s_mount_err = 0;
static int s_kv_mount_err = 0;

/* ── Protocol transport ─────────────────────────────────────────── */

static void session_end(void* ctx) {
    (void)ctx;
    MIK_DeploySessionReset();
    /* A client that paused the runtime and vanished must not leave it frozen. */
    mik__repl_set_paused(false);
}

static bool command_handler(MIKReplTransport* transport, uint8_t cmd_type, uint32_t payload_len,
                            void* ctx) {
    (void)ctx;
    /* Erase all: LittleFS will not unlink the open log file. */
    if (cmd_type == MIK_CMD_DEPLOY_ERASE_ALL) {
        mik_logfile_suspend();
        const bool handled = MIK_HandleDeployCommand(transport, cmd_type, payload_len);
        mik_logfile_resume();
        return handled;
    }
    /* The deploy and config handlers read their own payload. */
    if ((cmd_type >= MIK_CMD_DEPLOY_PUT && cmd_type <= MIK_CMD_DEPLOY_CHECKSUM) ||
        cmd_type == MIK_CMD_DEPLOY_BUILD || cmd_type == MIK_CMD_DEPLOY_CHECKSUM_LIST ||
        cmd_type == MIK_CMD_DEPLOY_KEEP_MANY) {
        return MIK_HandleDeployCommand(transport, cmd_type, payload_len);
    }
    if (cmd_type >= MIK_CMD_CONFIG_LIST && cmd_type <= MIK_CMD_KV_DELETE) {
        return MIK_HandleConfigCommand(transport, cmd_type, payload_len);
    }

    /* File pull reads its own payload. */
    if (cmd_type == MIK_CMD_FS_GET) {
        return mik__handle_fs_get(transport, payload_len);
    }

    mik__proto_drain(transport, payload_len);
    if (cmd_type == MIK_CMD_RESTART) {
        /* Ends the session; run_session's caller starts the next one. A chip
         * reset would also reset the USB controller and drop the host's port. */
        printf("[mikrojs] restart requested by host\n");
        s_host_restart = true;
        MIK_ProtocolStop();
        return true;
    }
    if (cmd_type == MIK_CMD_RUNTIME_PAUSE || cmd_type == MIK_CMD_RUNTIME_RESUME) {
        mik__repl_set_paused(cmd_type == MIK_CMD_RUNTIME_PAUSE);
        mik__proto_send_ok(transport);
        return true;
    }
    /* Outcome of the last staged-build install, read once after the restart. */
    if (cmd_type == MIK_CMD_DEPLOY_RESULT) {
        MIKDeployResult res;
        mik__rp2_take_deploy_result(&res);
        uint8_t buf[1 + 3 * 2 + sizeof(res.checksum) + sizeof(res.reason) + sizeof(res.detail)];
        size_t n = 0;
        buf[n++] = res.status;
        const char* fields[] = {res.checksum, res.reason, res.detail};
        for (const char* s : fields) {
            size_t len = strlen(s);
            buf[n++] = static_cast<uint8_t>(len & 0xFF);
            buf[n++] = static_cast<uint8_t>((len >> 8) & 0xFF);
            memcpy(buf + n, s, len);
            n += len;
        }
        mik__proto_send(transport, MIK_MSG_OK, buf, n);
        return true;
    }
    /* Log reset: clear the on-device log files. */
    if (cmd_type == MIK_CMD_LOG_RESET) {
        mik_logfile_reset();
        mik__proto_send_ok(transport);
        return true;
    }
    /* Unknown command: payload drained above to stay in sync. */
    return false;
}

/* ── Boot ───────────────────────────────────────────────────────── */

struct RuntimeFactory {
    MIKRunOptions* options;
    MIKConfig* config;
};

static MIKRuntime* create_runtime(void* opaque) {
    auto* factory = static_cast<RuntimeFactory*>(opaque);
    MIKRuntime* rt = MIK_NewRuntimeOptions(factory->options);
    mik__rp2_load_env(rt);
    MIK_RebuildEnv(rt);
    MIK_SetFSBasePath(rt, MIK_RP2_FS_MOUNT);
    MIK_SetAppDir(rt, MIK_APP_DIR);
    MIK_SetConfig(rt, factory->config);
    return rt;
}

/* One app lifetime: from loading the config to the end of the protocol
 * session (host restart command, client exit, or transport failure). */
static void run_session(size_t boot_free_heap) {
    const MIKPlatform* platform = MIK_GetPlatform();
    /* Each session, since env changes take effect on the in-place restart. */
    mik__rp2_apply_log_level();

    /* Recovery window: gives the host (or a double reset) a chance to skip
     * the app when it is crash-looping. Costs 500 ms per session. */
    bool safe_mode = mik__rp2_check_recovery(500);
    if (safe_mode) {
        printf("\n*** SAFE MODE: autorun skipped, dropping to REPL ***\n\n");
    }

    /* Before the config: an interrupted deploy swap decides which app is live. */
    MIK_DeployRecover();

    /* Install a staged build while no runtime holds the heap. Skipped in safe
     * mode, so a crashing install cannot keep the device out of the window. */
    if (!safe_mode) {
        mik__rp2_build_reconcile();
    }

    MIKConfig config;
    MIK_LoadConfig(MIK_RP2_FS_MOUNT MIK_APP_DIR, &config);

    /* Start file logging if configured (no-op when log_dir is empty). */
    mik_logfile_init(&config);

    /* Same ordering as the static_assert above, for a configured value. The
     * clamp is logged once the protocol is open, so USB carries it. */
    constexpr int kMaxBlockingMs = (MIK_RP2_WATCHDOG_TIMEOUT_S - kWatchdogMarginS) * 1000;
    const int blocking_ms = config.blocking_timeout_ms;
    if (blocking_ms > kMaxBlockingMs) config.blocking_timeout_ms = kMaxBlockingMs;

    /* From boot-time free heap, as on ESP32, not from what is free now. An
     * oversized memReserved is clamped so the device stays reachable. */
    MIKRunOptions options;
    MIK_DefaultOptions(&options);
    const size_t asked_reserve = config.mem_reserved;
    size_t reserved = asked_reserve;
    if (boot_free_heap - kMinJsHeap < reserved) reserved = boot_free_heap - kMinJsHeap;
    options.mem_limit = static_cast<int>(boot_free_heap - reserved);
    options.stack_size = config.stack_size > 0 ? config.stack_size : kJsStackSize * 2 / 3;

    RuntimeFactory factory = {&options, &config};
    MIKRuntime* rt = create_runtime(&factory);
    MIK_CaptureBootMemory(rt);

    /* A non-empty "tests" list in the deployed package.json means test mode.
     * Skipped in safe mode. */
    char** test_paths = nullptr;
    size_t test_count = 0;
    if (!safe_mode) {
        /* On failure the count stays 0 and the app boots as usual. */
        (void)MIK_LoadTests(MIK_RP2_FS_MOUNT MIK_APP_DIR, &test_paths, &test_count);
    }

    MIKReplTransport transport = {
        .read = mik__rp2_cdc_read,
        .write = mik__rp2_cdc_write,
        .ctx = nullptr,
        .chip_name = platform->get_chip_name(),
        .command_handler = command_handler,
        .command_handler_ctx = nullptr,
        .session_end = session_end,
        .session_end_ctx = nullptr,
    };
    MIK_ProtocolOpen(&transport);
    if (s_mount_err != 0) {
        platform->log(MIK_LOG_ERROR, "mikrojs", "filesystem mount failed: %d", s_mount_err);
    }
    if (s_kv_mount_err != 0) {
        platform->log(MIK_LOG_ERROR, "mikrojs", "kv mount failed: %d", s_kv_mount_err);
    }
    if (blocking_ms > kMaxBlockingMs) {
        platform->log(MIK_LOG_WARN, "mikrojs",
                      "watchdog.blocking %d ms must stay %d s under the %d s watchdog; "
                      "clamping to %d ms",
                      blocking_ms, kWatchdogMarginS, MIK_RP2_WATCHDOG_TIMEOUT_S, kMaxBlockingMs);
    }
    if (reserved != asked_reserve) {
        platform->log(MIK_LOG_ERROR, "mikrojs",
                      "memReserved %u leaves less than %u bytes for JS (free: %u); clamping "
                      "reserve to %u",
                      static_cast<unsigned>(asked_reserve), static_cast<unsigned>(kMinJsHeap),
                      static_cast<unsigned>(boot_free_heap), static_cast<unsigned>(reserved));
    }
    bool host_restart = s_host_restart;
    s_host_restart = false;
    if (test_count > 0) {
        /* After a restart the host asked for (mikro test), the app restarts in
         * place faster than the host reopens its session: hold the results
         * until it says hello, or run without it after 5 s. */
        if (host_restart) {
            MIK_ProtocolAttach(rt);
            MIK_ProtocolServeUntilHello(kHelloWaitMs);
            MIK_ProtocolDetach();
        }
        /* Each test file gets a fresh runtime; then one more for the session. */
        MIK_FreeRuntime(rt);
        MIK_RunTestManifest(&transport, test_paths, test_count, create_runtime, &factory);
        rt = create_runtime(&factory);
        MIK_ProtocolAttach(rt);
    } else {
        MIK_ProtocolAttach(rt);
        if (safe_mode) {
            platform->log(MIK_LOG_WARN, "mikrojs", "Safe mode: skipping entry point %s",
                          config.entry_point);
        } else {
            /* The device still serves the console; it says why nothing runs. */
            int rc = MIK_RunEntry(rt, config.entry_point);
            if (rc == -EINVAL && access(MIK_RP2_FS_MOUNT MIK_APP_DIR "/package.json", F_OK) != 0) {
                mik__print_line("No app to run: nothing is deployed");
            } else if (rc == -EINVAL) {
                mik__print_error_line("No app to run: package.json has no \"main\"");
            } else if (rc == -ENOENT) {
                mik__print_error_line("No app to run: entry %s not found", config.entry_point);
            }
        }
    }

    MIK_ProtocolServeLoop();

    MIK_ProtocolDetach();
    MIK_FreeRuntime(rt);
    MIK_ProtocolClose();
    MIK_FreeTests(test_paths, test_count);
    /* The next session reads the config again, which may name another log. */
    mik_logfile_close();
}

static void js_main(void* arg) {
    (void)arg;
    /* Logged by each session once its protocol is open. */
    s_mount_err = mik__rp2_fs_mount();
    s_kv_mount_err = mik__rp2_fs_mount_kv();
    MIK_SetDeviceStore(&mik__rp2_device_store);
    /* This task runs every session's protocol, so it sends the log frames. */
    mik__rp2_bind_log_task();

    size_t boot_free_heap = MIK_GetPlatform()->get_free_system_mem();
    if (boot_free_heap < kMinJsHeap) {
        printf("[mikrojs] not enough memory for the runtime: %u free\n",
               static_cast<unsigned>(boot_free_heap));
        vTaskSuspend(nullptr);
    }
    /* After the mount, which the ESP32 also leaves unwatched (a first-boot
     * format runs inside one call), and once this task will keep feeding it. */
    mik__rp2_watchdog_start();
    /* ESP32 resets the chip between sessions. Here the app restarts in place,
     * so USB stays enumerated and the host sees the new app's first output. */
    while (true) {
        run_session(boot_free_heap);
        mik__rp2_note_app_restart();
        mik__rp2_clear_wakeup_cause();
    }
}

int main(void) {
    /* SDK printf, panics and asserts go to UART0; USB carries only the protocol. */
    stdio_init_all();
#if defined(PICO_DEFAULT_UART_TX_PIN) && defined(PICO_DEFAULT_UART_RX_PIN)
    /* Held for the life of the firmware, so no app can take the console's pins. */
    (void)MIK_ClaimGpio(PICO_DEFAULT_UART_TX_PIN, "console");
    (void)MIK_ClaimGpio(PICO_DEFAULT_UART_RX_PIN, "console");
#endif
    mik__rp2_rtc_start();
    mik__rp2_usb_start();
    xTaskCreateStatic(js_main, "js", sizeof(js_stack) / sizeof(StackType_t), nullptr,
                      tskIDLE_PRIORITY + 1, js_stack, &js_tcb);
    vTaskStartScheduler();
}
