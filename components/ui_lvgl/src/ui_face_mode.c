/* --------------------------------------------------------------------------
 * ui_face_mode.c -- face selection (adhan / iqamah): the NVS record and the
 * pure command core. Rig only, under the same board guard as lvgl_port.c.
 *
 * What lives here:
 *   - ui_face_mode_load(): the boot-time read lvgl_port_start() makes;
 *   - ui_face_cmd(): the transport-free command core ("adhan" | "iqamah" |
 *     "show") a REPL or a route would call -- this file installs neither
 *     (docs/DEFERRED_WORK.md, "face-selection transport deferred").
 *
 * No LVGL and no lv_* call is made here: this object does not depend on the
 * widget tree, so ui_face_cmd() is safe from any task. It is not in the
 * face's single-owner contract for that reason.
 *
 * The whole body sits under the same board guard lvgl_port.c uses, so on V4
 * this file is an empty translation unit and no NVS symbol is referenced from
 * it; the V4 image does not move.
 * -------------------------------------------------------------------------- */

#include "pdl_pins.h"

#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)

#include "ui_face_mode.h"

#include "esp_log.h"
#include "nvs.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "ui_face";

/* Where the choice lives: NVS namespace "ui_lvgl", key "face", value "adhan"
 * or "iqamah". NVS is already up before lvgl_port_start() (boot_manager_init()
 * runs nvs_flash_init() first), so nothing is initialised here and this
 * component's REQUIRES gains only nvs_flash for the API. The namespace holds
 * nothing else; a future LVGL preference belongs under the same namespace. */
#define UI_FACE_NVS_NAMESPACE   "ui_lvgl"
#define UI_FACE_NVS_KEY         "face"
#define UI_FACE_STR_MAX         16u     /* "iqamah" + NUL, with slack */

/* Bench override, compile time, used ONLY when the NVS key is absent. Flip to
 * "iqamah" to photograph the iqamah face, revert before committing. Not a
 * product setting and not a build flag: the product path is the web UI
 * (Phase 4), and a stored NVS value always wins over this. */
#ifndef UI_FACE_DEFAULT
#define UI_FACE_DEFAULT         "adhan"
#endif

/* What this boot picked (ui_face_mode_load()), so "show" can tell a stored
 * value that still needs a reboot from one already running. */
static bool           s_loaded = false;
static ui_face_mode_t s_active = UI_FACE_ADHAN;

const char *ui_face_mode_name(ui_face_mode_t mode)
{
    return (mode == UI_FACE_IQAMAH) ? "iqamah" : "adhan";
}

static bool face_mode_parse(const char *text, ui_face_mode_t *out)
{
    if (text == NULL || out == NULL) {
        return false;
    }
    if (strcmp(text, "adhan") == 0) {
        *out = UI_FACE_ADHAN;
        return true;
    }
    if (strcmp(text, "iqamah") == 0) {
        *out = UI_FACE_IQAMAH;
        return true;
    }
    return false;
}

/* One read of the store, shared by the boot load and the "show" command so
 * both answer "what will the next boot use?" the same way.
 *
 *   FACE_NVS_VALID    the stored string parsed; *mode_out is its value
 *   FACE_NVS_ABSENT   the namespace or the key was never written
 *   FACE_NVS_INVALID  the stored string is neither name (or too long to be one)
 *   FACE_NVS_ERROR    NVS itself failed; *err_out carries the code
 *
 * `raw` receives what was stored (NUL-terminated, clamped to raw_sz) for the
 * log lines; it is empty when there was nothing to read. */
typedef enum {
    FACE_NVS_VALID = 0,
    FACE_NVS_ABSENT,
    FACE_NVS_INVALID,
    FACE_NVS_ERROR,
} face_nvs_result_t;

static face_nvs_result_t face_nvs_read(ui_face_mode_t *mode_out, char *raw,
                                       size_t raw_sz, esp_err_t *err_out)
{
    char buf[UI_FACE_STR_MAX];
    size_t len = sizeof buf;
    nvs_handle_t h;

    buf[0] = '\0';
    *mode_out = UI_FACE_ADHAN;
    *err_out = ESP_OK;
    if (raw != NULL && raw_sz > 0) {
        raw[0] = '\0';
    }

    esp_err_t err = nvs_open(UI_FACE_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return FACE_NVS_ABSENT;
    }
    if (err != ESP_OK) {
        *err_out = err;
        return FACE_NVS_ERROR;
    }

    err = nvs_get_str(h, UI_FACE_NVS_KEY, buf, &len);
    nvs_close(h);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return FACE_NVS_ABSENT;
    }
    if (err == ESP_ERR_NVS_INVALID_LENGTH) {
        /* Longer than UI_FACE_STR_MAX: cannot be either name. */
        if (raw != NULL && raw_sz > 0) {
            snprintf(raw, raw_sz, "%s", "(too long)");
        }
        return FACE_NVS_INVALID;
    }
    if (err != ESP_OK) {
        *err_out = err;
        return FACE_NVS_ERROR;
    }

    if (raw != NULL && raw_sz > 0) {
        snprintf(raw, raw_sz, "%s", buf);
    }
    if (!face_mode_parse(buf, mode_out)) {
        return FACE_NVS_INVALID;
    }
    return FACE_NVS_VALID;
}

ui_face_mode_t ui_face_mode_load(void)
{
    ui_face_mode_t mode = UI_FACE_ADHAN;
    char raw[UI_FACE_STR_MAX];
    esp_err_t err = ESP_OK;

    switch (face_nvs_read(&mode, raw, sizeof raw, &err)) {
    case FACE_NVS_VALID:
        ESP_LOGI(TAG, "face mode: %s (NVS %s/%s)", ui_face_mode_name(mode),
                 UI_FACE_NVS_NAMESPACE, UI_FACE_NVS_KEY);
        break;

    case FACE_NVS_ABSENT: {
        ui_face_mode_t def = UI_FACE_ADHAN;
        if (face_mode_parse(UI_FACE_DEFAULT, &def)) {
            mode = def;
            ESP_LOGI(TAG, "face mode: %s (NVS %s/%s absent; UI_FACE_DEFAULT "
                          "\"%s\")",
                     ui_face_mode_name(mode), UI_FACE_NVS_NAMESPACE,
                     UI_FACE_NVS_KEY, UI_FACE_DEFAULT);
        } else {
            mode = UI_FACE_ADHAN;
            ESP_LOGW(TAG, "UI_FACE_DEFAULT \"%s\" is neither \"adhan\" nor "
                          "\"iqamah\": using adhan", UI_FACE_DEFAULT);
        }
        break;
    }

    case FACE_NVS_INVALID:
        mode = UI_FACE_ADHAN;
        ESP_LOGW(TAG, "face mode: stored NVS %s/%s=\"%s\" is not \"adhan\" or "
                      "\"iqamah\" -> adhan",
                 UI_FACE_NVS_NAMESPACE, UI_FACE_NVS_KEY, raw);
        break;

    case FACE_NVS_ERROR:
    default:
        mode = UI_FACE_ADHAN;
        ESP_LOGW(TAG, "face mode: NVS %s/%s read failed (%s) -> adhan",
                 UI_FACE_NVS_NAMESPACE, UI_FACE_NVS_KEY, esp_err_to_name(err));
        break;
    }

    s_active = mode;
    s_loaded = true;
    return mode;
}

esp_err_t ui_face_cmd(const char *arg, char *out, size_t out_len)
{
    if (arg == NULL || out == NULL || out_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (strcmp(arg, "show") == 0) {
        ui_face_mode_t stored = UI_FACE_ADHAN;
        char raw[UI_FACE_STR_MAX];
        esp_err_t err = ESP_OK;

        switch (face_nvs_read(&stored, raw, sizeof raw, &err)) {
        case FACE_NVS_VALID:
            if (s_loaded && stored != s_active) {
                snprintf(out, out_len, "face = %s (stored; reboot to apply)",
                         ui_face_mode_name(stored));
            } else {
                snprintf(out, out_len, "face = %s", ui_face_mode_name(stored));
            }
            return ESP_OK;

        case FACE_NVS_ABSENT: {
            ui_face_mode_t def = UI_FACE_ADHAN;
            if (!face_mode_parse(UI_FACE_DEFAULT, &def)) {
                def = UI_FACE_ADHAN;
            }
            if (s_loaded && def != s_active) {
                snprintf(out, out_len, "face = %s (default; reboot to apply)",
                         ui_face_mode_name(def));
            } else {
                snprintf(out, out_len, "face = %s (default)",
                         ui_face_mode_name(def));
            }
            return ESP_OK;
        }

        case FACE_NVS_INVALID:
            snprintf(out, out_len, "face: stored value \"%s\" is invalid -> "
                                   "adhan on next boot", raw);
            return ESP_OK;

        case FACE_NVS_ERROR:
        default:
            snprintf(out, out_len, "face: NVS read failed: %s",
                     esp_err_to_name(err));
            return err;
        }
    }

    ui_face_mode_t mode;
    if (!face_mode_parse(arg, &mode)) {
        snprintf(out, out_len, "usage: face adhan | iqamah | show");
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(UI_FACE_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        snprintf(out, out_len, "face: NVS open failed: %s",
                 esp_err_to_name(err));
        return err;
    }
    err = nvs_set_str(h, UI_FACE_NVS_KEY, ui_face_mode_name(mode));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        snprintf(out, out_len, "face: save failed: %s", esp_err_to_name(err));
        return err;
    }
    snprintf(out, out_len, "face = %s (saved; reboot to apply)",
             ui_face_mode_name(mode));
    return ESP_OK;
}

#else /* !defined(PDL_UI_BACKEND_LVGL) */

/* Every board except the one that sets PDL_UI_BACKEND_LVGL: an empty
 * translation unit, the same shape as lvgl_port.c's #else arm. None of these
 * functions is defined or referenced on such a board, so the V4 image does not
 * move (the nvs_flash REQUIRES entry only reorders the link line, if at all;
 * re-measure). */

#endif /* PDL_UI_BACKEND_LVGL */
