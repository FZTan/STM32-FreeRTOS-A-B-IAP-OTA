#ifndef __BOOT_UPGRADE_H
#define __BOOT_UPGRADE_H

#include "boot_param.h"
#include "iap_def.h"
#include "Custom_Uart.h"
#include "main.h"

#ifdef __cplusplus
extern "C" {
#endif

void     Boot_Process(void);
uint8_t  Boot_GetInactiveSlot(const boot_param_t *param);
uint32_t Boot_GetSlotBase(uint32_t slot);
uint8_t  Boot_IsAppVectorValid(uint32_t app_addr);
void     Boot_JumpToApp(uint32_t app_addr);

#ifdef __cplusplus
}
#endif

#endif
