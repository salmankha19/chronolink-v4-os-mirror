#include "display_manager.h"
#include "font_engine.h"
#include "hal_display.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "display_manager";

/* display_manager_process_frame_wait() takes its timeout as a plain uint32_t
 * because display_manager.h has to stay includable by pure components
 * (display_faces.h, which display_faces_host_tests compiles with no ESP-IDF
 * header at all). Handing a uint32_t to xQueueReceive() is only sound while a
 * TickType_t is 32 bits wide, which holds for every ESP-IDF target; a
 * configUSE_16_BIT_TICKS build must fail here rather than silently truncate a
 * 1000-tick timeout to 1000 & 0xFFFF. */
_Static_assert(sizeof(TickType_t) == sizeof(uint32_t),
               "dm wait ticks assume 32-bit FreeRTOS ticks");

/* --------------------------------------------------------------------------
 * Internal state
 * -------------------------------------------------------------------------- */

static QueueHandle_t s_frame_queue = NULL;
static bool s_initialized = false;

/* Icon registry — populated at init time, read-only in hot path */
static struct {
    uint16_t id;
    const hal_gfx_color_t *data;
    int16_t w;
    int16_t h;
    bool valid;
} s_icons[DM_MAX_ICONS];

/* --------------------------------------------------------------------------
 * Icon registry
 * -------------------------------------------------------------------------- */

bool display_manager_register_icon(uint16_t id,
                                   const hal_gfx_color_t *data,
                                   int16_t w,
                                   int16_t h)
{
    if (!data || w <= 0 || h <= 0) {
        ESP_LOGE(TAG, "Invalid icon params id=%d", id);
        return false;
    }

    for (int i = 0; i < DM_MAX_ICONS; i++) {
        if (!s_icons[i].valid) {
            s_icons[i].id   = id;
            s_icons[i].data = data;
            s_icons[i].w    = w;
            s_icons[i].h    = h;
            s_icons[i].valid = true;
            ESP_LOGI(TAG, "Registered icon id=%d (%dx%d) @ %p", id, w, h, (const void *)data);
            return true;
        }
    }

    ESP_LOGW(TAG, "Icon registry full (max=%d), cannot register id=%d", DM_MAX_ICONS, id);
    return false;
}

/* --------------------------------------------------------------------------
 * Command executor (Core 1 hot path — no blocking, no allocation)
 * -------------------------------------------------------------------------- */

static void dm_execute_cmd(const dm_cmd_t *cmd)
{
    if (!cmd) return;

    switch (cmd->type) {
    case DM_CMD_CLEAR:
        HAL_GFX_FillRect(0, 0,
                         HAL_GFX_GetDisplayWidth(),
                         HAL_GFX_GetDisplayHeight(),
                         cmd->arg.clear.color);
        break;

    case DM_CMD_FILL_RECT:
        HAL_GFX_FillRect(cmd->arg.rect.x, cmd->arg.rect.y,
                         cmd->arg.rect.w, cmd->arg.rect.h,
                         cmd->arg.rect.color);
        break;

    case DM_CMD_DRAW_RECT:
        HAL_GFX_DrawRect(cmd->arg.rect.x, cmd->arg.rect.y,
                         cmd->arg.rect.w, cmd->arg.rect.h,
                         cmd->arg.rect.color);
        break;

    case DM_CMD_DRAW_LINE:
        HAL_GFX_DrawLine(cmd->arg.line.x0, cmd->arg.line.y0,
                         cmd->arg.line.x1, cmd->arg.line.y1,
                         cmd->arg.line.color);
        break;

    case DM_CMD_DRAW_CIRCLE:
        HAL_GFX_DrawCircle(cmd->arg.circle.cx, cmd->arg.circle.cy,
                           cmd->arg.circle.r,
                           cmd->arg.circle.color);
        break;

    case DM_CMD_FILL_CIRCLE:
        HAL_GFX_FillCircle(cmd->arg.circle.cx, cmd->arg.circle.cy,
                           cmd->arg.circle.r,
                           cmd->arg.circle.color);
        break;

    case DM_CMD_DRAW_ROUND_RECT:
        HAL_GFX_DrawRoundRect(cmd->arg.round_rect.x, cmd->arg.round_rect.y,
                              cmd->arg.round_rect.w, cmd->arg.round_rect.h,
                              cmd->arg.round_rect.r,
                              cmd->arg.round_rect.color);
        break;

    case DM_CMD_FILL_ROUND_RECT:
        HAL_GFX_FillRoundRect(cmd->arg.round_rect.x, cmd->arg.round_rect.y,
                              cmd->arg.round_rect.w, cmd->arg.round_rect.h,
                              cmd->arg.round_rect.r,
                              cmd->arg.round_rect.color);
        break;

    case DM_CMD_SET_CLIP:
        HAL_GFX_SetClip(cmd->arg.clip.x, cmd->arg.clip.y,
                        cmd->arg.clip.w, cmd->arg.clip.h);
        break;

    case DM_CMD_RESET_CLIP:
        HAL_GFX_ResetClip();
        break;

    case DM_CMD_BLIT_ICON: {
        int idx = -1;
        for (int i = 0; i < DM_MAX_ICONS; i++) {
            if (s_icons[i].valid && s_icons[i].id == cmd->arg.icon.icon_id) {
                idx = i;
                break;
            }
        }
        if (idx >= 0) {
            HAL_GFX_Blit(s_icons[idx].data,
                         s_icons[idx].w, s_icons[idx].h,
                         cmd->arg.icon.x, cmd->arg.icon.y,
                         0, 0,
                         s_icons[idx].w, s_icons[idx].h);
        } else {
            ESP_LOGW(TAG, "Icon id=%d not found", cmd->arg.icon.icon_id);
        }
        break;
    }

    case DM_CMD_SET_SCROLL_AREA:
        HAL_Display_SetScrollArea(cmd->arg.scroll_area.tfa,
                                  cmd->arg.scroll_area.vsa,
                                  cmd->arg.scroll_area.bfa);
        break;

    case DM_CMD_SET_SCROLL_START:
        HAL_Display_SetScrollStart(cmd->arg.scroll_start.vss);
        break;

    case DM_CMD_SWAP:
        HAL_Display_Show();
        break;

    case DM_CMD_DRAW_TEXT:
        font_engine_draw_text(cmd->arg.text.x, cmd->arg.text.y,
                              cmd->arg.text.color,
                              cmd->arg.text.font_id,
                              cmd->arg.text.text);
        break;

    case DM_CMD_DRAW_TEXT_SCALED:
        font_engine_draw_text_scaled(cmd->arg.text_scaled.x,
                                     cmd->arg.text_scaled.y,
                                     cmd->arg.text_scaled.font_id,
                                     cmd->arg.text_scaled.target_h,
                                     cmd->arg.text_scaled.text,
                                     NULL);
        break;

    case DM_CMD_DRAW_TEXT_TINT:
        font_engine_draw_text_scaled_tinted(cmd->arg.text_tint.x,
                                           cmd->arg.text_tint.y,
                                           cmd->arg.text_tint.font_id,
                                           cmd->arg.text_tint.target_h,
                                           cmd->arg.text_tint.fg,
                                           cmd->arg.text_tint.bg,
                                           cmd->arg.text_tint.text);
        break;

    case DM_CMD_NOP:
    default:
        break;
    }
}

/* --------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------- */

void display_manager_init(void)
{
    if (s_initialized) {
        ESP_LOGW(TAG, "Already initialized");
        return;
    }

    /* GFX layer needs to query backend runtime resolution */
    HAL_GFX_Init();

    s_frame_queue = xQueueCreate(DM_FRAME_QUEUE_DEPTH, sizeof(dm_frame_t));
    if (!s_frame_queue) {
        ESP_LOGE(TAG, "Failed to create frame queue (depth=%d)", DM_FRAME_QUEUE_DEPTH);
        return;
    }

    memset(s_icons, 0, sizeof(s_icons));

    s_initialized = true;
    ESP_LOGI(TAG, "Display manager ready (%dx%d, queue depth=%d, max cmds=%d)",
             HAL_GFX_GetDisplayWidth(),
             HAL_GFX_GetDisplayHeight(),
             DM_FRAME_QUEUE_DEPTH,
             DM_MAX_CMDS_PER_FRAME);
}

bool display_manager_submit_frame(const dm_frame_t *frame)
{
    /* No lock around xQueueSend(): a FreeRTOS queue is already safe to write
       from any number of tasks, and the frame is copied into the queue by value,
       so nothing else has to be serialised. The submit mutex that used to live
       here could only ever be uncontended -- ui_producer is the project's single
       producer (one task, core 0, at most one frame per 250 ms poll) -- and its
       5 ms timeout was a second way to drop a frame. One drop reason is left: a
       full queue. Ordering is unchanged for one producer (FIFO follows program
       order); with two concurrent producers the send order between them would be
       interleaved, which is why the single-producer fact is stated in the header
       rather than relying on the queue alone. */
    if (!s_initialized || !frame) {
        return false;
    }

    if (frame->cmd_count == 0) {
        return true; /* Nothing to do */
    }

    if (xQueueSend(s_frame_queue, frame, pdMS_TO_TICKS(5)) != pdPASS) {
        ESP_LOGW(TAG, "Frame queue full, dropping frame");
        return false;
    }

    return true;
}

/* --------------------------------------------------------------------------
 * Frame pump (consumer side — Core 1)
 * -------------------------------------------------------------------------- */

/* Dequeue at most one frame and execute it.
 *
 * wait_ticks is how long the caller is prepared to block for a frame:
 *
 *   0            -- the historical poll. Never blocks; returns false at once
 *                   when the queue is empty.
 *   pdMS_TO_TICKS(1000) -- core1_task. Parks in xQueueReceive() until a frame
 *                   is queued. The send itself is what unblocks it: the
 *                   producer's core-0 send dispatches this core-1 task, so the
 *                   frame is drawn on that cross-core wake-up -- not one tick
 *                   later and not after a sleep. The old loop slept a fixed
 *                   16 ms between polls, so a frame could wait that long; this
 *                   one waits for no timer at all while frames keep arriving,
 *                   and an idle system wakes once a second instead of 62 times
 *                   to find nothing.
 *
 * One frame per call, in FIFO order, so a burst queued while the consumer was
 * busy is drawn in the order the producer submitted it.
 *
 * Returns true when a frame was dequeued and executed.
 */
static bool dm_pump(TickType_t wait_ticks)
{
    if (!s_initialized || !s_frame_queue) {
        /* Nothing to wait on. Still honour the wait the caller asked for, so a
           caller that passes a timeout cannot turn into a spin: the contract is
           "wait up to wait_ticks", and with no queue there is nothing to return
           early for. */
        if (wait_ticks != 0) {
            vTaskDelay(wait_ticks);
        }
        return false;
    }

    dm_frame_t frame;
    if (xQueueReceive(s_frame_queue, &frame, wait_ticks) != pdPASS) {
        return false;
    }

    /* ------------------------------------------------------------------
     * Reset persistent state so frames are self-contained.
     * ------------------------------------------------------------------ */
    HAL_GFX_ResetClip();
    HAL_Display_SetScrollStart(0);

    uint8_t n = frame.cmd_count;
    if (n > DM_MAX_CMDS_PER_FRAME) {
        n = DM_MAX_CMDS_PER_FRAME;
    }

    bool swap_executed = false;
    const bool disable_swap = (frame.flags & DM_FRAME_FLAG_DISABLE_SWAP) != 0;

    for (uint8_t i = 0; i < n; i++) {
        const dm_cmd_t *cmd = &frame.cmds[i];

        if (cmd->type == DM_CMD_SWAP && disable_swap) {
            continue; /* honour DISABLE_SWAP flag */
        }

        dm_execute_cmd(cmd);

        if (cmd->type == DM_CMD_SWAP) {
            swap_executed = true;
        }
    }

    /* Force swap if requested and not already done (and not disabled) */
    if ((frame.flags & DM_FRAME_FLAG_FORCE_SWAP) && !swap_executed && !disable_swap) {
        HAL_Display_Show();
    }

    /* Every command in the frame was offered to the HAL, so reaching here
     * proves the producer -> queue -> core1_task -> driver chain even with
     * no panel attached. See docs/pr6-preflight.md section 6. */
    return true;
}

/* Retained NON-BLOCKING variant: drains at most one queued frame and returns
 * immediately. It has no caller in the tree today -- core1_task is the only
 * consumer and it uses the wait variant below -- and is kept for a future poll
 * consumer or a host test that owns its own timing. Do not mistake it for the
 * display pump. */
void display_manager_process_frame(void)
{
    (void)dm_pump(0);
}

bool display_manager_process_frame_wait(uint32_t ticks)
{
    return dm_pump((TickType_t)ticks);
}

void display_manager_clear_queue(void)
{
    if (s_frame_queue) {
        xQueueReset(s_frame_queue);
    }
}

