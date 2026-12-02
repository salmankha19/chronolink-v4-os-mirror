#pragma once
/* Minimal host stand-in for the ESP-IDF header of the same name, so
   components/svc_backlight/src/svc_backlight.c compiles and links off-device.
   Only the codes the service actually handles are defined; the values match
   ESP-IDF so a mistake in the service's comparisons shows up the same way. */
typedef int esp_err_t;
#define ESP_OK                      0
#define ESP_FAIL                   -1
#define ESP_ERR_NO_MEM              0x101
#define ESP_ERR_INVALID_ARG         0x102
#define ESP_ERR_INVALID_STATE       0x103
#define ESP_ERR_INVALID_SIZE        0x104
#define ESP_ERR_NOT_FOUND           0x105
#define ESP_ERR_NOT_SUPPORTED       0x106
#define ESP_ERR_TIMEOUT             0x107
#define ESP_ERR_NVS_NOT_INITIALIZED 0x1102

static inline const char *esp_err_to_name(esp_err_t err) { (void)err; return "host-stub"; }
