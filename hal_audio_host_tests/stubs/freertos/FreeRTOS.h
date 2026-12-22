#pragma once
/* Minimal host stand-in for the ESP-IDF header of the same name: the tick
   type, the ms -> ticks macro and vTaskDelay(), which is all the MAX98357A
   driver uses for its tON guard. */
#include <stdint.h>

typedef uint32_t TickType_t;
typedef int      BaseType_t;

#define pdMS_TO_TICKS(ms)  ((TickType_t)(ms))
#define pdTICKS_TO_MS(t)   ((uint32_t)(t))

#ifdef __cplusplus
extern "C" {
#endif

void vTaskDelay(TickType_t xTicksToDelay);

#ifdef __cplusplus
}
#endif
