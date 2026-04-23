#include <boot_param.h>

extern volatile uint32_t g_prepare_stage;

uint32_t Calc_CRC32(const uint8_t *buf, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFF;          // 初始值
    while (len--)
    {
        crc ^= *buf++;                  // 先异或当前字节
        for (uint8_t i = 0; i < 8; i++) // 处理 8 位
        {
            if (crc & 0x00000001)
                crc = (crc >> 1) ^ 0xEDB88320;  // 多项式 0xEDB88320
            else
                crc >>= 1;
        }
    }
    return ~crc;                        // 最后取反（等价于 ^ 0xFFFFFFFF）
}

void Param_SetDefault(boot_param_t *param)
{
    memset(param, 0, sizeof(boot_param_t));
    param->magic          = PARAM_MAGIC;
    param->struct_version = PARAM_STRUCT_VERSION;
    param->current_slot   = 0U;
    param->pending_slot   = 0U;
    param->upgrade_state  = 0U;
    param->app_confirmed  = 1U;
    param->params_crc32   = Calc_CRC32((const uint8_t *)param, sizeof(boot_param_t) - 4U);
}

uint8_t Param_Load(boot_param_t *param)
{
	/*
	PARAM_ADDR 是一个宏（通常在头文件里定义），代表存储参数的固定物理地址（比如 Flash 的某个扇区起始地址，例如 0x0800F000）。
	(const boot_param_t *) 是强制类型转换：把这个地址强行解释成一个指向 boot_param_t 结构体的指针。
	src 现在就指向了 Flash 中已经写好的参数数据（只读）。
	*/
    const boot_param_t *src = (const boot_param_t *)PARAM_ADDR;
	/*把从 src（即 PARAM_ADDR 地址）开始的 sizeof(boot_param_t) 个字节，
	完整拷贝到调用者传入的 param 指针所指向的内存区域。*/
    memcpy(param, src, sizeof(boot_param_t));

    if (param->magic != PARAM_MAGIC)
    {
        return 0;
    }

    uint32_t crc = Calc_CRC32((uint8_t *)param, sizeof(boot_param_t) - 4);
    if (crc != param->params_crc32)
    {
        return 0;
    }

    return 1;
}

static HAL_StatusTypeDef Flash_Erase_Sector(uint32_t sector)
{
    FLASH_EraseInitTypeDef erase = {0}; // 清零初始化擦除结构体
    uint32_t sector_error = 0;          // HAL 会把出错的扇区号写在这里

		g_prepare_stage = 14;
		__disable_irq();           // ← 关键！关闭全局中断
    HAL_FLASH_Unlock();                 // 【关键】解锁 Flash 写入保护
     
    erase.TypeErase    = FLASH_TYPEERASE_SECTORS; // 擦除类型 = 扇区擦除
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;   // 电压范围（2.7~3.6V，F4常用）
    erase.Sector       = sector;                  // 要擦的扇区号（这里会传入 FLASH_SECTOR_4）
    erase.NbSectors    = 1;                       // 只擦 1 个扇区
    g_prepare_stage = 15;
    HAL_StatusTypeDef ret = HAL_FLASHEx_Erase(&erase, &sector_error); // 执行擦除！
    
    HAL_FLASH_Lock();                             // 【关键】擦完立刻上锁
		__enable_irq();            // ← 关键！擦完立即打开中断
    return ret;                                   // 返回 HAL_OK / HAL_ERROR 等状态
}

/*
把数据按 32-bit（4 字节）字写入 Flash 指定地址。STM32 HAL 推荐用 HAL_FLASH_Program 按字/半字/字节编程，这里用最快的 WORD 模式。
*/
static HAL_StatusTypeDef Flash_Write_Words(uint32_t addr, const uint32_t *buf, uint32_t word_count)
{
    HAL_StatusTypeDef ret = HAL_OK;
	
		__disable_irq();           // ← 关键！关闭全局中断
    HAL_FLASH_Unlock();      // 解锁

    for (uint32_t i = 0; i < word_count; i++)
    {
        ret = HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr + i * 4, buf[i]);  // 编程类型 = 32-bit word
        if (ret != HAL_OK)
        {
            break; // 一旦出错立刻停止
        }
    }
    HAL_FLASH_Lock(); // 上锁
		__enable_irq();            // ← 关键！写完立即打开中断
    return ret;
}
/*
把整个 boot 参数结构体完整保存到 Flash，带 CRC 自校验 + 写入后立即验证，是 Param_Load 的反向操作。
*/
uint8_t Param_Save(boot_param_t *param)
{
	  g_prepare_stage = 8;
    param->magic = PARAM_MAGIC;
	  g_prepare_stage = 9;
    param->params_crc32 = Calc_CRC32((uint8_t *)param, sizeof(boot_param_t) - 4);

	  g_prepare_stage = 10;
    if (Flash_Erase_Sector(FLASH_SECTOR_4) != HAL_OK)
    {
			  g_prepare_stage = 11;
        return 0;
    }
    //写入整个结构体（按 32-bit 字写入）
		g_prepare_stage = 12;
    if (Flash_Write_Words(PARAM_ADDR, (uint32_t *)param, sizeof(boot_param_t) / 4) != HAL_OK)
    {
			  g_prepare_stage = 13;
        return 0;
    }

    boot_param_t verify;
    memcpy(&verify, (void *)PARAM_ADDR, sizeof(boot_param_t));
		
    //读取回验证（防止 Flash 写入失败）
    if (memcmp(&verify, param, sizeof(boot_param_t)) != 0)
    {
        return 0;
    }

    return 1;
}

uint32_t Flash_GetSector(uint32_t addr)
{
    if (addr < 0x08004000) return FLASH_SECTOR_0;
    else if (addr < 0x08008000) return FLASH_SECTOR_1;
    else if (addr < 0x0800C000) return FLASH_SECTOR_2;
    else if (addr < 0x08010000) return FLASH_SECTOR_3;
    else if (addr < 0x08020000) return FLASH_SECTOR_4;
    else if (addr < 0x08040000) return FLASH_SECTOR_5;
    else if (addr < 0x08060000) return FLASH_SECTOR_6;
    else if (addr < 0x08080000) return FLASH_SECTOR_7;
    else if (addr < 0x080A0000) return FLASH_SECTOR_8;
    else if (addr < 0x080C0000) return FLASH_SECTOR_9;
    else if (addr < 0x080E0000) return FLASH_SECTOR_10;
    else return FLASH_SECTOR_11;
}

uint8_t Flash_Erase_ByAddress(uint32_t start_addr, uint32_t size)
{
    uint32_t end_addr = start_addr + size - 1;
    uint32_t start_sector = Flash_GetSector(start_addr);
    uint32_t end_sector   = Flash_GetSector(end_addr);

    FLASH_EraseInitTypeDef erase = {0};
    uint32_t sector_error = 0;

    erase.TypeErase    = FLASH_TYPEERASE_SECTORS;
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;
    erase.Sector       = start_sector;
    erase.NbSectors    = end_sector - start_sector + 1;

    HAL_FLASH_Unlock();
    HAL_StatusTypeDef ret = HAL_FLASHEx_Erase(&erase, &sector_error);
    HAL_FLASH_Lock();

    return (ret == HAL_OK) ? 1 : 0;
}
