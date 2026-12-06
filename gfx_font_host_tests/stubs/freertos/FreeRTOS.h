#pragma once
/* Minimal host stand-in for the ESP-IDF header of the same name: the tick
   type and the two macros the ST7796S init/reset timing uses. */
#include <stdint.h>

typedef uint32_t TickType_t;
typedef int      BaseType_t;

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

#ifdef __cplusplus
}
#endif
