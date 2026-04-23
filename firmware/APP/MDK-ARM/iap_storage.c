#include "iap_storage.h"

// ====================== 获取非活跃槽位 ======================
uint8_t IAP_GetInactiveSlot(const boot_param_t *param)
{
    // 当前有效是 A → 新包写 B；当前有效是 B → 新包写 A
    return (param->current_slot == SLOT_A) ? SLOT_B : SLOT_A;
}

// ====================== 获取槽位基地址 ======================
uint32_t IAP_GetSlotBase(uint32_t slot)
{
    return (slot == SLOT_A) ? APP_A_ADDR : APP_B_ADDR;
}

// ====================== 安全 Flash 写入（处理对齐） ======================
// 向 Flash 地址 addr 写入 len 字节的数据
// 这是 App 写 A/B 区最关键的函数！必须 4 字节对齐
uint8_t Flash_Write_Buffer(uint32_t addr, const uint8_t *data, uint32_t len)
{
    if (len == 0) return 1;

    HAL_FLASH_Unlock();

    // 1. 先处理前面未对齐的部分
    uint32_t first_word = 0;
    if (addr % 4 != 0)
    {
        // 读取当前 4 字节，合并新数据，再写回
			  uint32_t aligned = addr & ~3U;           // 0x08001000
			  first_word = *(uint32_t *)aligned;       // 正确读出 0x11223344
        uint32_t bytes_to_first = 4 - (addr % 4);
        if (bytes_to_first > len) bytes_to_first = len;

        memcpy((uint8_t *)&first_word + (addr % 4), data, bytes_to_first);
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, aligned, first_word) != HAL_OK)
        {
            HAL_FLASH_Lock();
            return 0;
        }
        addr += bytes_to_first;
        data += bytes_to_first;
        len -= bytes_to_first;
    }

    // 2. 按 4 字节整字写入主体部分
    while (len >= 4)
    {
        uint32_t word;
        memcpy(&word, data, 4);
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr, word) != HAL_OK)
        {
            HAL_FLASH_Lock();
            return 0;
        }
        addr += 4;
        data += 4;
        len -= 4;
    }

    // 3. 处理最后不足 4 字节的尾部
    if (len > 0)
    {
        uint32_t last_word = *(uint32_t *)(addr & ~3U);   // 读出旧 4 字节
        memcpy((uint8_t *)&last_word + (addr % 4), data, len);
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr & ~3U, last_word) != HAL_OK)
        {
            HAL_FLASH_Lock();
            return 0;
        }
    }

    HAL_FLASH_Lock();
    return 1;
}