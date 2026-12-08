#pragma once

#include "boot_events.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Run the provisioning steps (logging, factory reset, NVS, FATFS, OTA log),
   then HAL_Init(), core_os_init() and core_os_start().

   Returns 0 when every stage succeeded. Returns -1 on the first failed stage
   and publishes no OK / HANDOFF OK / READY for it; it publishes
   BOOT_STATUS_FAIL only when the event bus already exists (i.e. only for a
   core_os_start() failure -- a core_os_init() failure happens before the bus
   is created, so the log is the only evidence). The caller must not start
   services on -1 and must not mark the OTA image valid -- the image is
   unproven, so leaving it unmarked keeps rollback available. This function
   itself does not restart or roll back; that belongs to the caller, and
   app_main() does it: on -1 it calls
   esp_ota_mark_app_invalid_rollback_and_reboot() and halts only if that
   returns (no rollback candidate). See docs/DEFERRED_WORK.md A4 for the
   no-candidate case. */
int boot_manager_init(boot_flags_t flags);
int boot_manager_start(void);
boot_stage_t boot_manager_get_stage(void);
void boot_manager_notify_stage(boot_stage_t stage, boot_status_t status);

#ifdef __cplusplus
}
#endif
