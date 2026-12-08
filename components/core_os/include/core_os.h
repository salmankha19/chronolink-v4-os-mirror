#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_err.h"

#include "boot_events.h"

/* Kernel init: create the queues and the heartbeat timer. Does NOT start the
 * scheduler and does not create tasks.
 *
 * Returns ESP_OK on success, including when the heartbeat timer could not be
 * created or started -- that is DEGRADED: a warning is logged and the kernel
 * carries on, because the bus, the state manager and the display manager are
 * already up and a missing 1 Hz EVENT_BOOT_HEALTH is not worth refusing to
 * boot.
 *
 * Returns ESP_ERR_NO_MEM when either queue could not be created. That is
 * FATAL for the caller: nothing after it in this function ran, so there is no
 * event bus (event_bus_init() is never reached), no state manager and no
 * display manager -- and no queue to publish BOOT_STATUS_FAIL on. The
 * severity table lives once, at the top of core_os.c. */
esp_err_t core_os_init(boot_flags_t boot_flags);

/* Kernel start: create the four tasks (event dispatcher, state dispatcher,
 * core0, core1) and pin them to their cores.
 *
 * Returns ESP_FAIL when any of the four task creates fails -- the log line
 * names the task and the FreeRTOS result. That is FATAL for the caller: with
 * no event dispatcher nothing drains the bus, and with no core1 pump no frame
 * is ever drawn, so boot must not report READY.
 *
 * Returns ESP_OK otherwise, including the BOOT_FLAG_SAFE_MODE early return,
 * which is a deliberate skip (no dispatcher, no pump) and not a failure. */
esp_err_t core_os_start(void);

/* Return the state mailbox queue handle so other modules can post events. */
QueueHandle_t core_os_get_state_queue(void);
