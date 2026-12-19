/* NimBLE's controller transport on the CYW43439. HCI packets cross the chip's
 * shared bus behind a 4-byte header: a 24-bit length the driver fills in,
 * then the H4 packet type. Modelled on the Pico SDK's
 * btstack_hci_transport_cyw43.c. */

#include <string.h>

#include "cyw43.h"
#include "nimble/hci_common.h"
#include "nimble/transport.h"
#include "os/os_mbuf.h"
#include "rp2_ble_transport.h"

#define MIK_H4_CMD 0x01
#define MIK_H4_ACL 0x02
#define MIK_H4_EVT 0x04

/* The header, then the largest packet: a 255-byte event, or ACL data for the
 * 256-byte ATT MTU, rounded up to the bus's 4-byte reads. A packet longer
 * than the buffer stops the driver on an assert, so err on the long side. */
#define MIK_BUF_SIZE (4 + 268)

static uint8_t s_rx[MIK_BUF_SIZE] __attribute__((aligned(4)));
/* Senders hold the cyw43 lock, so one buffer serves the host task and the JS task. */
static uint8_t s_tx[MIK_BUF_SIZE] __attribute__((aligned(4)));
static volatile bool s_ready = false;

void mik__rp2_ble_transport_ready(bool ready) {
    s_ready = ready;
}

void ble_transport_ll_init(void) {
}

/* Sends s_tx with the cyw43 lock held; 0 or a BLE_ERR_* code. */
static int mik__rp2_ble_send_locked(uint8_t type, size_t len) {
    s_tx[3] = type;
    return cyw43_bluetooth_hci_write(s_tx, 4 + len) == 0 ? 0 : BLE_ERR_HW_FAIL;
}

int ble_transport_to_ll_cmd_impl(void* buf) {
    const uint8_t* cmd = buf;
    size_t len = 3 + cmd[2];
    int rc = BLE_ERR_HW_FAIL;
    if (s_ready) {
        CYW43_THREAD_ENTER;
        memcpy(s_tx + 4, cmd, len);
        rc = mik__rp2_ble_send_locked(MIK_H4_CMD, len);
        CYW43_THREAD_EXIT;
    }
    ble_transport_free(buf);
    return rc;
}

int ble_transport_to_ll_acl_impl(struct os_mbuf* om) {
    size_t len = OS_MBUF_PKTLEN(om);
    int rc = BLE_ERR_HW_FAIL;
    if (s_ready && len <= MIK_BUF_SIZE - 4) {
        CYW43_THREAD_ENTER;
        os_mbuf_copydata(om, 0, len, s_tx + 4);
        rc = mik__rp2_ble_send_locked(MIK_H4_ACL, len);
        CYW43_THREAD_EXIT;
    }
    os_mbuf_free_chain(om);
    return rc;
}

/* Called by the driver, from its task with the cyw43 lock held, when the
 * controller has packets. NimBLE queues them for the host task. */
void cyw43_bluetooth_hci_process(void) {
    uint32_t len = 0;
    while (cyw43_bluetooth_hci_read(s_rx, sizeof(s_rx), &len) == 0 && len > 4) {
        if (!s_ready) continue;
        const uint8_t* data = s_rx + 4;
        size_t n = len - 4;
        if (s_rx[3] == MIK_H4_EVT) {
            if (n > MYNEWT_VAL(BLE_TRANSPORT_EVT_SIZE)) continue;
            /* No scanning, so no advertising reports to mark discardable. */
            void* evt = ble_transport_alloc_evt(0);
            if (!evt) continue;
            memcpy(evt, data, n);
            ble_transport_to_hs_evt(evt);
        } else if (s_rx[3] == MIK_H4_ACL) {
            struct os_mbuf* om = ble_transport_alloc_acl_from_ll();
            if (!om) continue;
            if (os_mbuf_append(om, data, n) != 0) {
                os_mbuf_free_chain(om);
                continue;
            }
            ble_transport_to_hs_acl(om);
        }
    }
}
