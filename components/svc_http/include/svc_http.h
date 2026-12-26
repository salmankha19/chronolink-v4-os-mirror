#pragma once

#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t svc_http_start(void);

/* Copy the device API token into `out`, NUL-terminated.
 *
 * That is the secret every state-changing request carries as
 * "X-Chronolink-Auth: Bearer <token>" (require_auth()). It is the value
 * load_or_generate_api_token() put in NVS at boot -- or the ephemeral one when
 * NVS was unavailable -- so `out` stays valid until the next reboot.
 *
 * READ-ONLY: this never generates, rotates or prints the token, so it cannot
 * change what the running server accepts.
 *
 * Returns
 *   ESP_OK                copied; `out` holds `cap`-bounded NUL-terminated text
 *   ESP_ERR_INVALID_ARG   `out` is NULL, or `cap` is too small for the token
 *                         plus its terminator (17 bytes today: 16 hex chars)
 *   ESP_ERR_INVALID_STATE no token is loaded / server not up: svc_http_start()
 *                         has not run, or it failed before httpd_start()
 */
esp_err_t svc_http_get_api_token(char *out, size_t cap);

#ifdef __cplusplus
}
#endif
