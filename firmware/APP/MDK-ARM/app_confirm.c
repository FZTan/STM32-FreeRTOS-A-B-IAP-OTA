#include "app_confirm.h"
#include <stdio.h>

void App_ConfirmUpgradeIfNeeded(void)
{
    boot_param_t param;

    printf("[APP] === Confirm check START ===\r\n");

    if (!Param_Load(&param))
    {
        printf("[APP] Param_Load failed!\r\n");
        return;
    }

    printf("[APP] Loaded: state=%u, confirmed=%u, current_slot=%u, pending_slot=%u\r\n",
           param.upgrade_state, param.app_confirmed, param.current_slot, param.pending_slot);

    if ((param.upgrade_state == UPGRADE_DONE) && (param.app_confirmed == 0U))
    {
        printf("[APP] detect unconfirmed new app, confirming...\r\n");

        param.current_slot       = param.pending_slot;
        param.active_app_version = param.pending_app_version;
        param.active_app_size    = param.pending_app_size;
        param.active_app_crc32   = param.pending_app_crc32;

        param.app_confirmed  = 1U;
        param.boot_try_count = 0U;
        param.upgrade_state  = UPGRADE_IDLE;
        param.last_error     = BOOT_ERR_NONE;

        uint8_t save_ret = Param_Save(&param);
        if (save_ret)
        {
            printf("[APP] confirm success, current_slot=%s\r\n", (param.current_slot == SLOT_A) ? "A" : "B");
        }
        else
        {
            printf("[APP] *** Param_Save FAILED during confirm! ***\r\n");
        }
    }
    else
    {
        printf("[APP] No need to confirm (state=%u, confirmed=%u)\r\n", param.upgrade_state, param.app_confirmed);
    }

    printf("[APP] === Confirm check END ===\r\n");
}
