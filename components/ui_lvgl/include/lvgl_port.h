#pragma once

#include "esp_err.h"

/* LVGL port -- ChronoLink V4 OS, rig only (`PDL_UI_BACKEND_LVGL`).
 *
 * App band (layer 6, LVGL_MIGRATION_PLAN.md section 0): the owner of the LVGL
 * task and of LVGL's draw buffers. Started by app_main() at the slot where the
 * other boards call ui_producer_start() (main/main.c, inside
 * `#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)`), so exactly one
 * of the two drawing tasks exists: on this board ui_producer is never started,
 * it is the only caller of display_manager_submit_frame(), and the kernel's
 * core1_task pump therefore blocks on an empty queue and never draws. The
 * kernel is not touched -- it stays backend-agnostic.
 *
 * The implementation is compiled only when the selected board header
 * (pdl_pins.h -> pdl_pins_<board>.h) defines PDL_UI_BACKEND_LVGL, i.e. on the
 * ES3C40P rig today. V4 keeps the legacy display pump and this API is not
 * referenced there -- calling it on such a board is a link error by design,
 * not a stub that pretends to work.
 *
 * Not thread-safe and not meant to be: the LVGL task owns the widget tree and
 * is the only flush caller (plan section 5). */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialise LVGL and start its drawing task.
 *
 * Reads the frame size from the display HAL (`HAL_Display_GetWidth/Height`,
 * which already resolved the board's mounting: 480x320 on the rig), allocates
 * two internal DMA-capable draw strips, registers the display driver, starts
 * the 1 ms tick and creates `lvgl_task` pinned to core 1.
 *
 * Requires `HAL_Display_Init()` to have run (the boot HAL init does it before
 * core_os_start()).
 *
 * @return ESP_OK on success; ESP_ERR_INVALID_STATE when the display HAL
 *         reports no frame or the port is already started; ESP_ERR_NO_MEM when the draw
 *         buffers or the display registration cannot be allocated; ESP_FAIL
 *         when the task cannot be created. Any error means no frame is ever
 *         drawn; the caller (app_main) logs it and continues, the same way the
 *         rest of the app band treats a failed UI start -- the clock, Wi-Fi and
 *         the HTTP portal keep running on a blank panel.
 */
esp_err_t lvgl_port_start(void);

#ifdef __cplusplus
}
#endif
