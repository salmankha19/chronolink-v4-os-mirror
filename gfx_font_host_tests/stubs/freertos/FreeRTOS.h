#pragma once
/* Minimal host stand-in for the ESP-IDF header of the same name: the tick
   type and the two macros the ST7796S init/reset timing uses. */
#include <stdint.h>

typedef uint32_t TickType_t;
typedef int      BaseType_t;

/* The driver's scratch-ownership check (hal_display_st7796s.c, under
   #ifdef CHRONOLINK_TEST_HOOKS, which this suite's CFLAGS define) records
   xTaskGetCurrentTaskHandle() and asserts it never changes. There is one "task"
   on the host, so a fixed handle keeps that assert meaningful instead of passing
   by accident: owner and current are the same non-NULL value on every call. */
typedef void    *TaskHandle_t;

#define pdMS_TO_TICKS(ms)  ((TickType_t)(ms))
#define pdTICKS_TO_MS(t)   ((uint32_t)(t))
#define portMAX_DELAY      ((TickType_t)0xFFFFFFFFu)
#define pdTRUE             1
#define pdFALSE            0

#ifdef __cplusplus
extern "C" {
#endif

void vTaskDelay(TickType_t xTicksToDelay);
void taskYIELD(void);

static inline TaskHandle_t xTaskGetCurrentTaskHandle(void) { return (TaskHandle_t)&xTaskGetCurrentTaskHandle; }

#ifdef __cplusplus
}
#endif
