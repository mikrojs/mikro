/* FreeRTOS heap and failure hooks. */

#include <reent.h>
#include <stdlib.h>

#include "FreeRTOS.h"
#include "pico/platform.h"
#include "task.h"

/* One heap for everything: pico_malloc already serialises malloc/free with a
 * mutex. heap_3 is not used because it suspends the scheduler around malloc,
 * and blocking on that mutex with the scheduler suspended is illegal. */
void* pvPortMalloc(size_t size) {
    return malloc(size);
}

void vPortFree(void* ptr) {
    free(ptr);
}

/* newlib's own heap lock, a no-op by default: mallinfo() walks the heap
 * outside pico_malloc's mutex. Never blocks, so it is legal inside that mutex. */
void __malloc_lock(struct _reent* r) {
    (void)r;
    vTaskSuspendAll();
}

void __malloc_unlock(struct _reent* r) {
    (void)r;
    (void)xTaskResumeAll();
}

size_t xPortGetFreeHeapSize(void) {
    return 0;
}

void vPortInitialiseBlocks(void) {
}

void vApplicationStackOverflowHook(TaskHandle_t task, char* name) {
    (void)task;
    panic("stack overflow in task %s", name);
}

void vApplicationMallocFailedHook(void) {
    panic("FreeRTOS allocation failed");
}
