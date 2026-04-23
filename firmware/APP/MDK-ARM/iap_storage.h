#ifndef __IAP_STORAGE_H
#define __IAP_STORAGE_H

#include "iap_def.h"
#include <boot_param.h>

uint8_t IAP_GetInactiveSlot(const boot_param_t *param);           // 返回当前不活跃的槽位
uint32_t IAP_GetSlotBase(uint32_t slot);                         // 返回槽位基地址

// 安全写入缓冲区（自动处理 4 字节对齐 + 未对齐尾部）
uint8_t Flash_Write_Buffer(uint32_t addr, const uint8_t *data, uint32_t len);

#endif
