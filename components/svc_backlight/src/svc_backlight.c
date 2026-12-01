/*
 * svc_backlight.c
 *
 * ChronoLink V4 OS -- LCD backlight level (service, layer 5). See
 * svc_backlight.h for the contract; this file is the whole implementation and
 * is deliberately small: one HIL init, one HIL write, one config key.
 *
 * The two things that are easy to get wrong, both handled below:
 *
 *   1. `hil_backlight_init()` leaves the channel at duty 0. If the boot path
 *      returned without writing a level the panel would stay dark for the
 *      whole uptime and look exactly like a broken display. start() therefore
 *      applies a level before it returns, on every path that has a live
 *      channel.
 *   2. The level must be one number in one place. It is persisted in
 *      svc_config (`backlight_percent`) and applied here, never cached
 *      separately in a way that could drift: set_percent() writes the config
 *      key and the duty from the same argument.
 */
#include "svc_backlight.h"

#include "backlight_api.h"
#include "svc_config.h"
#include "esp_log.h"

static const char *TAG = "svc_backlight";

/* True once hil_backlight_init() has succeeded: the LEDC channel owns the pad
   and accepts levels. False means this board has no driven backlight (or the
   peripheral refused), so set_percent() only persists. */
static bool s_ready = false;

/* Last level this service applied or was handed, 0..100. */
static uint8_t s_percent = SVC_BACKLIGHT_PERCENT_MIN;

esp_err_t svc_backlight_start(void)
{
    if (s_ready) {
        return ESP_OK;   /* idempotent: leave the level where it is */
    }

    if (!hil_backlight_init()) {
        ESP_LOGE(TAG, "hil_backlight_init() failed -- no backlight on this board, "
                      "panel stays dark; the clock keeps running");
        return ESP_ERR_NOT_SUPPORTED;
    }

    /* Duty is 0 right now, so the panel is dark at this instant. Read the
       persisted level and write it immediately -- every path below ends in a
       hil_backlight_set() call. */
    uint8_t  percent     = (uint8_t)SVC_CONFIG_BACKLIGHT_PERCENT_DEFAULT;
    bool     from_config = false;
    svc_config_t cfg;

    esp_err_t cfg_err = svc_config_get(&cfg);
    if (cfg_err == ESP_OK) {
        percent     = cfg.backlight_percent;
        from_config = true;
    } else {
        /* Not fatal: the default is a lit panel, which is what a board with no
           saved config (or a dead NVS) should show. */
        ESP_LOGW(TAG, "svc_config_get() failed (%s) -- using the default level",
                 esp_err_to_name(cfg_err));
    }

    /* Defence in depth: svc_config validates on load and on write, but a level
       above 100 here would mean a schema bug, and the duty must not inherit it. */
    if (percent > SVC_BACKLIGHT_PERCENT_MAX) {
        ESP_LOGW(TAG, "level %u%% out of range -- clamping to %u%%",
                 (unsigned)percent, (unsigned)SVC_BACKLIGHT_PERCENT_MAX);
        percent = (uint8_t)SVC_BACKLIGHT_PERCENT_MAX;
    }

    if (!hil_backlight_set(percent)) {
        ESP_LOGE(TAG, "hil_backlight_set(%u) failed -- panel stays dark",
                 (unsigned)percent);
        return ESP_FAIL;
    }

    s_ready   = true;
    s_percent = percent;

    ESP_LOGI(TAG, "backlight at %u%% (%s level)", (unsigned)percent,
             from_config ? "persisted" : "default");
    return ESP_OK;
}

esp_err_t svc_backlight_set_percent(uint8_t percent)
{
    /* Reject, do not clamp: a caller that sends 101 has a bug (or a hand-edited
       JSON body) and silently turning it into 100 would hide it. */
    if (percent > SVC_BACKLIGHT_PERCENT_MAX) {
        ESP_LOGW(TAG, "rejected level %u%%: valid range is %u..%u",
                 (unsigned)percent,
                 (unsigned)SVC_BACKLIGHT_PERCENT_MIN,
                 (unsigned)SVC_BACKLIGHT_PERCENT_MAX);
        return ESP_ERR_INVALID_ARG;
    }

    /* Hardware first, then NVS. The panel is the observable effect, and keeping
       it responsive matters more than the write order: a dead NVS must not stop
       the user from dimming the screen. The level is only "lost" at the next
       reboot, and the error below tells the caller that. */
    if (s_ready) {
        if (!hil_backlight_set(percent)) {
            ESP_LOGE(TAG, "hil_backlight_set(%u) failed", (unsigned)percent);
            return ESP_FAIL;
        }
    } else {
        /* No backlight on this board (or LEDC init failed): store the value
           anyway so a reflash onto a working board comes up at the intended
           level instead of the default. */
        ESP_LOGD(TAG, "no live backlight channel; storing %u%% only",
                 (unsigned)percent);
    }

    s_percent = percent;

    esp_err_t err = svc_config_set_backlight_percent(percent);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%u%% applied but not persisted: %s",
                 (unsigned)percent, esp_err_to_name(err));
    }
    return err;
}

uint8_t svc_backlight_get_percent(void)
{
    return s_percent;
}
