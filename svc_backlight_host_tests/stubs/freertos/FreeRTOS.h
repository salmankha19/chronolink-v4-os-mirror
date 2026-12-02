#pragma once
/* Minimal host stand-in for the FreeRTOS surface svc_backlight.c uses.
   Ticks are 1 ms (portTICK_PERIOD_MS 1) because the test drives a virtual
   millisecond clock; the service converts ticks to ms with
   portTICK_PERIOD_MS, so a different tick rate would only change the units.

   The extern "C" guards matter: the component is compiled as C while the test
   driver is C++, so an unguarded declaration here would give the stubs C++
   linkage and break the link. The real FreeRTOS headers guard the same way. */
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t TickType_t;
typedef int      BaseType_t;
typedef void    *TaskHandle_t;
typedef void    *SemaphoreHandle_t;
typedef void    *QueueHandle_t;

#define pdTRUE             1
#define pdFALSE            0
#define pdPASS             1
#define pdFAIL             0
#define portTICK_PERIOD_MS 1u
#define pdMS_TO_TICKS(ms)  ((TickType_t)(ms))
#define tskIDLE_PRIORITY   0

TickType_t        xTaskGetTickCount(void);
void              vTaskDelay(TickType_t ticks);
BaseType_t        xTaskCreatePinnedToCore(void (*fn)(void *), const char *name,
                                          uint32_t stack, void *arg, unsigned prio,
                                          TaskHandle_t *out, int core);
uint32_t          ulTaskNotifyTake(BaseType_t clear, TickType_t ticks);
BaseType_t        xTaskNotifyGive(TaskHandle_t task);
SemaphoreHandle_t xSemaphoreCreateMutex(void);
BaseType_t        xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks);
BaseType_t        xSemaphoreGive(SemaphoreHandle_t sem);

#ifdef __cplusplus
}
#endif
