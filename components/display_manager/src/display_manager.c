#include "display_manager.h"
#include "font_engine.h"
#include "hal_display.h"
#include "pdl_pins.h"   /* PDL_UI_BACKEND_LVGL: the board's UI-backend fact */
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

/* --------------------------------------------------------------------------
 * Panel failure recovery state (core 1 only, except s_panel_generation)
 * -------------------------------------------------------------------------- */

/* Bumped once per successful re-init. Written here, read by ui_producer on core
 * 0 -- one aligned 32-bit word, so a plain load/store is enough and no lock is
 * needed (see the contract in the header). volatile because the reader's loop
 * would otherwise be free to cache it. */
static volatile uint32_t s_panel_generation = 0;

/* 0 while a re-init has never failed; otherwise the wait that was applied before
 * the most recent failed attempt (1 s, then doubling, capped at 30 s). */
static uint32_t   s_recovery_backoff_ms = 0;
static TickType_t s_recovery_retry_at   = 0;

/* Set the first time the policy declines to recover a panel that has never
 * drawn anything. One line, not one per frame: the condition is a property of
 * the build (which backend was linked in), not an event, and it cannot change
 * on its own. */
static bool       s_never_drawn_logged  = false;

/* Recovery ladder bounds. Not in the header: the producer's contract is the
 * generation counter, not the schedule. */
#define DM_RECOVERY_BACKOFF_MIN_MS 1000u
#define DM_RECOVERY_BACKOFF_MAX_MS 30000u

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
            HAL_GFX_BlitRect(s_icons[idx].data,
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
 * Panel failure recovery (Core 1, cold path)
 *
 * Called after a frame has been executed, never per command. Reads the run of
 * consecutive router failures that hal_gfx now keeps and, at
 * DM_RECOVERY_FAIL_THRESHOLD, runs
 * HAL_Display_Deinit -> HAL_Display_Init -> HAL_GFX_Init -> ClearFailureState.
 *
 * Why the threshold is per frame and why 8: a frame is at most
 * DM_MAX_CMDS_PER_FRAME (16) commands, and a wedged panel fails every one, so a
 * dead panel crosses 8 inside one frame. A single transient error cannot reach
 * it, and any successful router call resets the run, so what this reacts to is
 * "eight failures in a row with no success between them" -- a panel that has
 * stopped accepting commands, not a blip.
 *
 * Precondition (HAL_GFX_EverDrawn): recovery only applies to a panel that has
 * drawn at least once since its last re-init. A backend that has never drawn is
 * a capability or build problem, not a wedge, and its re-init would "succeed"
 * without changing anything -- see the guard below. That one rule covers
 * BACKEND_NONE, both refusing stub backends and any refusing backend added
 * later, instead of one special case per backend.
 *
 * What a successful re-init costs: HAL_Display_ST7796S_Init() spends ~300 ms in
 * vTaskDelay (10 + 120 inside the init sequence, 10 + 20 after it, plus 20 + 120
 * in the hardware reset) and then pushes a full-screen clear -- 153 600 pixels,
 * ~300 KB, ~123 ms at the default 20 MHz polled SPI. That is well inside one
 * second, on the consumer task, on a path that runs only when the alternative is
 * a permanently frozen picture.
 *
 * That clear is BACKEND-INTERNAL: it is the tail of st7796s_run_init_sequence(),
 * which writes RAMWR data straight to the bus. It is not a routed draw --
 * HAL_Display_Init() calls only s_ops->init(), and nothing on the init path
 * reaches hal_gfx -- so it does NOT set HAL_GFX_EverDrawn(). That is the point: a
 * re-init cannot certify "this panel works" on its own evidence. The bit is
 * cleared below (ClearFailureState(), right after a re-init that returned
 * HAL_OK) and is set again only by the first routed draw that succeeds, which on
 * a working panel is the repaint the generation bump forces:
 * s_panel_generation++ -> ui_producer notices on its next 250 ms poll ->
 * first_frame -> the face draws -> routed success -> bit set.
 *
 * The ladder on failure: attempt, fail, wait 1 s; fail again, wait 2 s; then 4,
 * 8, 16, capped at 30 s, retried for ever -- but only where the re-init itself
 * keeps failing. A failed HAL_Display_Init() never reaches ClearFailureState(), so
 * the bit stays set and the run stays over the threshold, and the next window
 * retries.
 *
 * A re-init that SUCCEEDS is one shot per successful-draw epoch.
 * ClearFailureState() clears the bit, so if no routed draw succeeds afterwards
 * the next 8-failure run is declined by the guard below: no second attempt, no
 * loop, one W line. Intended, not incidental -- a panel that re-initialises
 * HAL_OK but cannot draw is not helped by re-initialising it again, and each
 * attempt costs ~300 ms of delays plus the full-screen clear above. The trade,
 * recorded so it is a decision rather than an accident: a panel that would have
 * needed two consecutive re-inits to come back now gets one. It gets a second
 * only if some draw succeeds in between -- and a panel that draws is not the case
 * this rule is for.
 *
 * The wait is compared with a signed tick difference so a tick-counter wrap
 * cannot turn it into a 49-day one. Any success resets the ladder, so a panel
 * that recovers is not left with a 30 s delay on its next hiccup.
 */
static void dm_recover_panel_if_needed(void)
{
    if (HAL_GFX_GetConsecutiveFailures() < DM_RECOVERY_FAIL_THRESHOLD) {
        return;
    }

    /* Nothing here has ever drawn, so nothing here can be recovered by
       re-initialising it. Every backend that answers errors from the start --
       a stub that refuses every op, no backend at all, a driver whose bus never
       came up -- also answers HAL_OK to its own init, so the attempt would
       "succeed", the next frame would fail again, and the ladder would retry
       for ever at its 30 s cap: ~300 ms of init delays plus a full-screen clear
       per cycle, on the consumer task, for a fault re-init cannot touch. The
       failures are a capability or build answer, not a wedge.

       A real wedge is different, and stays recoverable: it drew before it
       wedged, so HAL_GFX_EverDrawn() is true. (A re-init clears the bit, and the
       repaint the generation bump forces sets it again within one producer poll of
       250 ms if the panel is working -- which is precisely what "recovery worked"
       means here.)

       Logged once, at W, not per frame and not at E: the clock is not misbehaving
       and nothing is being retried, so there is nothing to escalate.

       The "for ever" in the paragraph above is what this prevents -- and it is not
       the one-shot rule doing it here: a backend that never draws never sets the
       bit at all, so it gets zero attempts, not one per successful-draw epoch.
       Left alone the loop would be unbounded: each re-init returns HAL_OK, the
       ClearFailureState() below clears the bit, the repaint fails again, the run
       crosses 8 again, and the next window tries again. */
    if (!HAL_GFX_EverDrawn()) {
        if (!s_never_drawn_logged) {
            s_never_drawn_logged = true;
            ESP_LOGW(TAG,
                     "panel: %u consecutive failures but no draw has ever "
                     "succeeded (last err %d) -- not re-initialising: a "
                     "capability or build problem, not a wedge",
                     (unsigned)HAL_GFX_GetConsecutiveFailures(),
                     HAL_GFX_GetLastError());
        }
        return;
    }

    /* Kept as an explicit fast path. The rule above already covers this case --
       a NONE backend never draws successfully, so its bit never sets -- but
       saying it here costs one compare and keeps the headless answer readable
       without reasoning about the bit. A headless build selects no backend, and
       then the router answers HAL_ERR_INIT for every drawing call whatever
       happens: a re-init would "succeed" (the router soft-fails by design) and
       the generation would bump once per frame for ever. With a real backend
       this cannot be NONE after a successful init. */
    if (HAL_Display_GetBackend() == HAL_DISPLAY_BACKEND_NONE) {
        return;
    }

    TickType_t now = xTaskGetTickCount();
    if (s_recovery_backoff_ms != 0 && (int32_t)(now - s_recovery_retry_at) < 0) {
        return;   /* still inside the backoff window */
    }

    /* One log line per attempt, not per failing command: the counters say how
     * bad it is, so the line only has to say "attempting". */
    ESP_LOGW(TAG, "panel: %u consecutive failures (last err %d, %u total), re-initialising",
             (unsigned)HAL_GFX_GetConsecutiveFailures(),
             HAL_GFX_GetLastError(),
             (unsigned)HAL_GFX_GetFailureCount());

    /* The router keeps its mutex across Deinit, so re-init is safe; the backend
     * releases the SPI device, the panel state and the fill scratch. A failed
     * deinit is logged and Init is still attempted: the router clears its
     * "initialized" flag either way, so Init cannot answer "already initialized"
     * and report a false success. */
    hal_status_t st = HAL_Display_Deinit();
    if (st != HAL_OK) {
        ESP_LOGW(TAG, "panel: deinit reported %d, re-initialising anyway", (int)st);
    }

    st = HAL_Display_Init();
    if (st == HAL_OK) {
        /* Re-query the runtime size and reset the clip rect: the panel that just
         * came back is the source of truth again, and a stale clip would silently
         * crop every frame. */
        HAL_GFX_Init();
        HAL_GFX_ClearFailureState();
        s_panel_generation++;
        s_recovery_backoff_ms = 0;
        ESP_LOGI(TAG, "panel: re-initialised (%dx%d), generation %u",
                 HAL_GFX_GetDisplayWidth(), HAL_GFX_GetDisplayHeight(),
                 (unsigned)s_panel_generation);
        return;
    }

    /* Failed: climb the ladder 1 s -> 2 s -> 4 s -> ... -> 30 s. */
    if (s_recovery_backoff_ms == 0) {
        s_recovery_backoff_ms = DM_RECOVERY_BACKOFF_MIN_MS;
    } else if (s_recovery_backoff_ms < DM_RECOVERY_BACKOFF_MAX_MS) {
        s_recovery_backoff_ms *= 2u;
        if (s_recovery_backoff_ms > DM_RECOVERY_BACKOFF_MAX_MS) {
            s_recovery_backoff_ms = DM_RECOVERY_BACKOFF_MAX_MS;
        }
    }
    s_recovery_retry_at = now + pdMS_TO_TICKS(s_recovery_backoff_ms);

    ESP_LOGE(TAG, "panel: re-init failed (%d), next attempt in %u ms",
             (int)st, (unsigned)s_recovery_backoff_ms);
}

uint32_t display_manager_get_panel_generation(void)
{
    return s_panel_generation;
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

/* --------------------------------------------------------------------------
 * Single-drawer contract (docs/LVGL_MIGRATION_PLAN.md section 5)
 * -------------------------------------------------------------------------- */

#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)

/* A board whose header sets PDL_UI_BACKEND_LVGL (today: pdl_pins_es3c40p.h) has
 * one drawing task -- lvgl_task -- and one flush owner: the LVGL port's flush
 * callback. display_manager is the legacy pump's executor and stays
 * backend-agnostic: it includes no LVGL header, knows nothing about the widget
 * tree, and never learns which UI a board runs. It does know, from the board
 * header it already reads its pins and capabilities from, that the panel is not
 * its to draw on.
 *
 * So on such a board a submit is REFUSED instead of queued: the frame never
 * reaches core1_task, which therefore keeps parking on an empty queue. Before
 * this, the only thing keeping the pump off the glass was that ui_producer is
 * never started there (main/main.c) -- a fact about one call site, which a new
 * caller would have broken silently: a torn panel first, the ST7796S
 * scratch-ownership assert after it. Now the rejection sits where every frame
 * has to pass: the one public way into the queue.
 *
 * Refused, not accepted-and-dropped: `false` is this function's existing
 * failure answer (so is the queue-full path's), and a caller that ignores it
 * draws nothing, which is the intent. One warning per boot, not per frame: the
 * condition is a property of the build, and at the 250 ms poll rate a per-frame
 * line would flood the serial log and bury the lines that matter. */
static bool s_submit_refused_logged = false;

static bool dm_refuse_lvgl_board(void)
{
    if (!s_submit_refused_logged) {
        s_submit_refused_logged = true;
        ESP_LOGW(TAG, "frame refused: PDL_UI_BACKEND_LVGL is set, LVGL owns the "
                      "panel and this executor must not draw it (logged once)");
    }
    return false;
}

#endif /* PDL_UI_BACKEND_LVGL */

bool display_manager_submit_frame(const dm_frame_t *frame)
{
#if defined(PDL_UI_BACKEND_LVGL) && (PDL_UI_BACKEND_LVGL)
    /* Before the initialised/empty checks, so an uninitialised manager on such a
       board still gets the one-line reason instead of a silent false. The body
       below stays compiled and unchanged on this board -- it is unreachable, and
       on V4 this whole block preprocesses away, so the V4 translation unit is
       the one it was before this guard existed. */
    (void)frame;
    return dm_refuse_lvgl_board();
#endif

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
#ifdef CHRONOLINK_TEST_HOOKS
/* See the pause blocks inside dm_pump(). */
static bool s_pause_exit_pending = false;
#endif

static bool dm_pump(TickType_t wait_ticks)
{
#ifdef CHRONOLINK_TEST_HOOKS
    /* Test-hook quiesce (POST /debug/panel, CHRONOLINK_TEST_HOOKS builds only).
     * core1_task is the only caller of dm_pump(), so s_pause_exit_pending has a
     * single writer and needs no lock. Set when a frame was abandoned because
     * the panel was paused; the first pump call after the pause ends bumps the
     * panel generation -- the same signal the panel-recovery path uses, so
     * ui_producer notices on its next 250 ms poll and repaints everything,
     * because a probe painted over whatever the panel was showing. Nothing in
     * this block exists in the production image. */

    /* Cap the park so a pause request is seen promptly. The handler waits a
     * bounded time for the ack set below, and an idle pump parked in
     * xQueueReceive() for core1_task's full second would blow that budget --
     * every stop point is inside this function, so the pump has to run to reach
     * one. 100 ms leaves the handler's 500 ms budget room for one in-flight
     * command (~125 ms at 20 MHz for a full-panel fill) with margin to spare,
     * costs ten idle wake-ups a second, and shortens how long a resume takes to
     * be noticed by the same factor. Test-hook builds only. */
    const TickType_t hook_wait_cap = pdMS_TO_TICKS(100);
    if (wait_ticks > hook_wait_cap) {
        wait_ticks = hook_wait_cap;
    }

    if (HAL_Display_TestHookPaused()) {
        /* Drop frames queued while paused: they describe a screen the panel no
         * longer shows, and the repaint on resume supersedes them. Honour the
         * caller's wait so core1_task cannot turn into a spin. */
        s_pause_exit_pending = true;
        /* Parked: nothing drawn, nothing queued, no scratch claimed -- one of
         * the stop points the HTTP handler's ack poll is waiting for. */
        HAL_Display_TestHookAckPause();
        if (s_frame_queue) {
            xQueueReset(s_frame_queue);
        }
        if (wait_ticks != 0) {
            vTaskDelay(wait_ticks);
        }
        return false;
    }
    if (s_pause_exit_pending) {
        s_pause_exit_pending = false;
        s_panel_generation++;
        ESP_LOGW(TAG, "panel generation -> %u (test-hook pause ended)",
                 (unsigned)s_panel_generation);
    }
#endif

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

#ifdef CHRONOLINK_TEST_HOOKS
        if (HAL_Display_TestHookPaused()) {
            /* A probe started while this frame was in flight. Stop at a command
             * boundary so the rest of the frame cannot paint over the probe's
             * pixels; the generation bump on resume repaints. The ack goes here
             * because this boundary is quiescent: the previous command's
             * transfers are complete (every send helper is a synchronous polling
             * transfer) and the next one has not started. */
            s_pause_exit_pending = true;
            HAL_Display_TestHookAckPause();
            break;
        }
#endif

        if (cmd->type == DM_CMD_SWAP && disable_swap) {
            continue; /* honour DISABLE_SWAP flag */
        }

        dm_execute_cmd(cmd);

        if (cmd->type == DM_CMD_SWAP) {
            swap_executed = true;
        }
    }

#ifdef CHRONOLINK_TEST_HOOKS
    if (s_pause_exit_pending || HAL_Display_TestHookPaused()) {
        /* Frame abandoned (see the check in the loop): no forced swap, no
         * recovery accounting -- the probe owns the panel until resume and the
         * resume bump repaints the screen. A pause that arrived after the last
         * command is acked here, so it does not have to wait for the next call. */
        s_pause_exit_pending = true;
        HAL_Display_TestHookAckPause();
        return false;
    }
#endif

    /* Force swap if requested and not already done (and not disabled) */
    if ((frame.flags & DM_FRAME_FLAG_FORCE_SWAP) && !swap_executed && !disable_swap) {
        HAL_Display_Show();
    }

#if defined(CHRONOLINK_DEBUG_FORCE_PANEL_FAULT)
    /* Bench-only, one shot. An absent panel does NOT generate router errors --
     * the ST7796S init returns HAL_OK with nothing connected and polled SPI
     * transmits "succeed" (see hal_gfx.h) -- so the recovery path below is
     * unreachable on a bench with the panel unplugged. This makes the first
     * frame that carried a command look like a panel that has just failed
     * DM_RECOVERY_FAIL_THRESHOLD calls in a row, so the real policy runs:
     * threshold -> Deinit/Init -> generation bump -> producer repaint.
     * Compiled out unless the build defines CHRONOLINK_DEBUG_FORCE_PANEL_FAULT
     * (set in the git-ignored platformio.local.ini). */
    static bool s_fault_injected = false;
    if (!s_fault_injected && n > 0) {
        s_fault_injected = true;
        ESP_LOGW(TAG, "DEBUG: injecting %d panel failures (bench build)",
                 DM_RECOVERY_FAIL_THRESHOLD);
        HAL_GFX_InjectFailures(DM_RECOVERY_FAIL_THRESHOLD);
    }
#endif

    /* Every command in the frame was offered to the HAL, so the failure run
     * hal_gfx kept now describes this frame. Checked once per frame -- see
     * dm_recover_panel_if_needed() for why 8 is reached inside one frame when
     * the panel is wedged and why a transient error cannot reach it. */
    dm_recover_panel_if_needed();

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

