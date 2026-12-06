# Display Manager

## Purpose
Zero-malloc frame executor. Producers build lightweight dm_frame_t command
lists and hand them to a FreeRTOS queue; the consumer (Core 1 / core1_task)
blocks on that queue, wakes when a frame arrives and executes it via HAL_GFX.

There is no mutex on the submit path. `xQueueSend()` is safe from any task by
itself and the frame is copied by value, so the only shared state is the queue.
The project has exactly one producer (`ui_producer`, core 0), which is what makes
queue order equal submission order.

## Memory
3 slots (`DM_FRAME_QUEUE_DEPTH`), each `sizeof(dm_frame_t)` = 772 bytes
(`4 + DM_MAX_CMDS_PER_FRAME x sizeof(dm_cmd_t)`), so about 2.3 KB in total at
`DM_MAX_TEXT_LEN` 32. The queue is created by `xQueueCreate()` in
`display_manager_init()`; there is no heap allocation in the execution hot path
and none after init.

## Integration
Runs on Core 1 through core1_task, which calls
`display_manager_process_frame_wait(pdMS_TO_TICKS(1000))` in a loop: one frame
per wake. A blocked `xQueueReceive()` is unblocked **by the send itself**, so the
producer's core-0 `xQueueSend()` dispatches the core-1 consumer and the frame is
drawn on that wake-up -- not one tick later, and with no timer involved while
frames keep arriving. The 1 s timeout is only the idle backstop: it bounds how
long the pump sleeps between frames, and being bounded (not `portMAX_DELAY`) is
what keeps a lost frame from freezing the pump for ever.

Any task can submit frames using `display_manager_submit_frame()`; a frame that
cannot be queued within 5 ms -- the queue is full -- is dropped with a warning.
`display_manager_process_frame()` is the retained non-blocking variant and
`display_manager_clear_queue()` empties the queue; neither has a caller in the
tree today (the pump uses the wait variant). Both stay in the API for a future
poll consumer, a host test, or a mode switch.

