/* The Pico 2 W side of native:mikro/ble (mikrojs/ble_port.h): upstream NimBLE
 * over the CYW43439's HCI. Upstream NimBLE cannot be deinitialised, so its
 * port layer and host task start once per boot. Stopping halts the host and
 * clears its services, and the next start runs the host again. */

#include <cstdlib>
#include <cstring>

#include "FreeRTOS.h"
#include "os/os.h"
extern "C" {
/* Declares ble_hs_stop without C linkage of its own, and ble_hs.h includes
 * it, so it comes first. */
#include "host/ble_hs_stop.h"
}
#include "host/ble_hs.h"
#include "mikrojs/ble_port.h"
#include "mikrojs/errors.h"
#include "mikrojs/platform.h"
#include "nimble/nimble_port.h"
#include "pico/cyw43_arch.h"
#include "pico/unique_id.h"
#include "rp2_ble_transport.h"
#include "rp2_cyw43.h"
#include "semphr.h"
#include "task.h"

/* The host's service counts, which ble_gatts_count_cfg only ever adds to.
 * ble_hs_priv.h is private to the host. */
extern "C" uint16_t ble_hs_max_attrs;
extern "C" uint16_t ble_hs_max_services;
extern "C" uint16_t ble_hs_max_client_configs;

/* Above the JS task, below the cyw43 driver's. */
static constexpr UBaseType_t kHostTaskPriority = tskIDLE_PRIORITY + 2;
static constexpr uint32_t kHostTaskStackWords = 1024;
/* The host task, its queues and the first sync need this much. nimble_port_init
 * does not check its allocations (a NULL event queue trips configASSERT later),
 * so check first. */
static constexpr size_t kMinFreeHeap = 16 * 1024;
/* ble_hs_stop gives connections BLE_HOST_STOP_TIMEOUT_MS (2 s) to close. */
static constexpr uint32_t kStopTimeoutMs = 3000;

/* Allocated with the port, so starting the host cannot fail. */
struct MIKBleHostTaskMem {
    StaticTask_t tcb;
    StackType_t stack[kHostTaskStackWords];
};

static bool s_port_up = false;
static MIKBleHostTaskMem* s_host_mem = nullptr;
static TaskHandle_t s_host_task = nullptr;
static SemaphoreHandle_t s_stopped = nullptr;
static ble_hs_stop_listener s_stop_listener;

static void mik__ble_host_task(void* param) {
    (void)param;
    nimble_port_run();
}

int mik__ble_port_init(void) {
    if (!s_port_up && MIK_GetPlatform()->get_free_system_mem() < kMinFreeHeap) {
        return MIK_ERR_BLE_STACK_INIT_FAILED;
    }
    int err = mik__rp2_cyw43_ensure(MIK_RP2_CYW43_BLE);
    if (err == PICO_OK) {
        /* Loads the chip's Bluetooth firmware, once per power-up. */
        err = cyw43_bluetooth_hci_init();
        if (err != 0) mik__rp2_cyw43_release(MIK_RP2_CYW43_BLE);
    }
    if (err != 0) {
        MIK_BLE_LOGE("Bluetooth controller: %s", mik__rp2_cyw43_strerror(err));
        return MIK_ERR_BLE_CONTROLLER_INIT_FAILED;
    }
    if (!s_port_up) {
        s_stopped = xSemaphoreCreateBinary();
        s_host_mem = static_cast<MIKBleHostTaskMem*>(malloc(sizeof(MIKBleHostTaskMem)));
        if (!s_stopped || !s_host_mem) {
            if (s_stopped) vSemaphoreDelete(s_stopped);
            s_stopped = nullptr;
            free(s_host_mem);
            s_host_mem = nullptr;
            mik__rp2_cyw43_release(MIK_RP2_CYW43_BLE);
            return MIK_ERR_BLE_STACK_INIT_FAILED;
        }
        nimble_port_init();
        s_port_up = true;
    }
    mik__rp2_ble_transport_ready(true);
    return 0;
}

void mik__ble_port_start_host(void) {
    if (!s_host_task) {
        /* nimble_port_init queued the first start. */
        s_host_task = xTaskCreateStatic(mik__ble_host_task, "nimble", kHostTaskStackWords,
                                        nullptr, kHostTaskPriority, s_host_mem->stack,
                                        &s_host_mem->tcb);
    } else {
        ble_hs_sched_start();
    }
}

static void mik__ble_on_stopped(int status, void* arg) {
    (void)status;
    (void)arg;
    xSemaphoreGive(s_stopped);
}

int mik__ble_port_stop(void) {
    int rc = ble_hs_stop(&s_stop_listener, mik__ble_on_stopped, nullptr);
    if (rc == 0) {
        if (xSemaphoreTake(s_stopped, pdMS_TO_TICKS(kStopTimeoutMs)) != pdTRUE) {
            MIK_BLE_LOGW("host stop timed out");
        }
    } else if (rc != BLE_HS_EALREADY) {
        MIK_BLE_LOGW("ble_hs_stop failed: %d", rc);
    }
    /* The next start registers its services afresh. */
    ble_gatts_reset();
    ble_hs_max_attrs = 0;
    ble_hs_max_services = 0;
    ble_hs_max_client_configs = 0;
    mik__rp2_ble_transport_ready(false);
    mik__rp2_cyw43_release(MIK_RP2_CYW43_BLE);
    return 0;
}

int mik__ble_port_select_address(uint8_t* own_addr_type) {
    uint8_t addr[6];
    int rc = mik__ble_port_address(addr);
    if (rc != 0) return rc;
    /* NimBLE takes addresses least significant byte first. */
    uint8_t le[6];
    for (int i = 0; i < 6; i++) le[i] = addr[5 - i];
    rc = ble_hs_id_set_rnd(le);
    if (rc != 0) return rc;
    *own_addr_type = BLE_OWN_ADDR_RANDOM;
    return 0;
}

int mik__ble_port_address(uint8_t out[6]) {
    /* A static random address from the board's unique ID, so it stays the same
     * across boots. The chip's own address can be a fixed default when its OTP
     * is unset, and the WiFi MAC it derives from needs the chip powered. */
    pico_unique_board_id_t uid;
    pico_get_unique_board_id(&uid);
    memcpy(out, &uid.id[2], 6);
    out[0] |= 0xc0; /* the two top bits mark a static random address */
    return 0;
}

/* The CYW43 driver has no TX power control. */
int mik__ble_port_get_tx_power(void) {
    return 0;
}

int mik__ble_port_set_tx_power(int dbm) {
    (void)dbm;
    return PICO_ERROR_GENERIC;
}

void mik__ble_port_lock(void) {
    taskENTER_CRITICAL();
}

void mik__ble_port_unlock(void) {
    taskEXIT_CRITICAL();
}
