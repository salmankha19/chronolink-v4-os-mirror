#pragma once
/* Minimal host stand-in for the ESP-IDF header of the same name. The driver
   includes freertos/task.h for vTaskDelay() (reset / init timing) and
   taskYIELD() (between fill chunks); FreeRTOS.h carries the declarations too,
   so this is only a forwarding header. */
#include "freertos/FreeRTOS.h"
