#ifndef __IAP_TASK_H
#define __IAP_TASK_H

#include "stm32f4xx_hal.h"
#include "cmsis_os.h"
#include "iap_def.h"

void IAP_Task_Init(void);

uint8_t IAP_BeginUpgrade(uint32_t slot_base,
                         uint32_t file_size,
                         uint32_t file_crc32,
                         uint32_t app_version,
                         uint8_t target_slot);

uint8_t IAP_WriteDataChunk(uint32_t offset, const uint8_t *data, uint32_t len);
uint8_t IAP_EndUpgrade(void);

uint8_t  IAP_IsBusy(void);
uint32_t IAP_GetReceivedSize(void);
uint32_t IAP_GetExpectedSize(void);
uint8_t  IAP_GetTargetSlot(void);

#endif
