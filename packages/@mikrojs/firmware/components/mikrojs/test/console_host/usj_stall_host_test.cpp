// Host regression test for the USB-Serial/JTAG console write path in
// mik_serial_io.cpp, compiled against the fake driver in esp_idf_fake.h.
//
// With a computer attached but no program reading the port, the TX ring fills
// and stays full. Writes must then give up within 2 s in total and drop until
// the host takes a packet or sends bytes, instead of blocking on every write.
#include <stdio.h>

#include "esp_idf_fake.h"

#ifndef MIK_SERIAL_SRC
#define MIK_SERIAL_SRC "../../mik_serial_io.cpp"
#endif
#include MIK_SERIAL_SRC

bool mik__proto_send_in_progress = false;
bool MIK_ClaimGpio(int, const char*) {
    return true;
}
void MIK_WakeFromISR(void) {}
void MIK_SetEnvVar(MIKRuntime*, const char*, const char*) {}

static int g_failures = 0;

static void check(bool ok, const char* what) {
    printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) g_failures++;
}

// 200 log lines of 80 bytes: far more than the 2 KB ring holds.
static void write_lines(int count) {
    char line[80];
    memset(line, 'x', sizeof(line));
    for (int i = 0; i < count; i++) mik__console_write(line, sizeof(line));
}

static void run_host(int ticks) {
    for (int i = 0; i < ticks; i++) fake_tick();
}

int main() {
    g_now = 5000;
    mik__console_init();

    printf("== no program reading ==\n");
    g_host_rate = 0;
    write_lines(200);
    printf("  blocked %u ms in total\n", (unsigned)g_blocked);
    check(g_blocked <= 2000, "writes block at most 2 s in total");

    printf("== a program opens the port ==\n");
    g_host_rate = 1;
    run_host(100);
    size_t before = g_accepted;
    write_lines(1);
    check(g_accepted == before + 80, "the next write reaches the ring");

    printf("== bytes from the host end the stall ==\n");
    g_host_rate = 0;
    write_lines(200);
    g_blocked = 0;
    char buf[8];
    g_rx = "r";
    mik__console_read(buf, sizeof(buf));
    write_lines(10);
    check(g_blocked > 0, "the next write waits for the ring again");
    check(g_blocked <= 2000, "and gives up within 2 s");

    printf("== reinstall after light sleep ends the stall ==\n");
    write_lines(200);
    mik__serial_io_detach_usb();
    mik__serial_io_attach_usb();
    before = g_accepted;
    write_lines(1);
    check(g_accepted == before + 80, "the next write reaches the new ring");

    printf("== slow reader after a long idle ==\n");
    mik__serial_io_detach_usb();
    mik__serial_io_attach_usb();
    g_host_rate = 1;
    g_now += 60000;
    before = g_accepted;
    write_lines(200);
    check(g_accepted == before + 200 * 80, "a burst larger than the ring loses nothing");

    if (g_failures) {
        printf("\nFAIL: %d check(s) failed\n", g_failures);
        return 1;
    }
    printf("\nPASS\n");
    return 0;
}
