#pragma once
/* Minimal host stand-in for the ESP-IDF header of the same name. The driver
   includes freertos/task.h for vTaskDelay(); FreeRTOS.h carries the
   declaration too, so this is only a forwarding header. */
#include "freertos/FreeRTOS.h"
