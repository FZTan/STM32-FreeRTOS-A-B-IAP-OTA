#include "boot_upgrade.h"

/* ========== Boot 设计原则 ==========
 * 1) current_slot = “最后确认成功”的槽位，只能由 App 自确认成功后修改。
 * 2) pending_slot = “正在准备 / 正在下载 / 正在试运行”的槽位。
 * 3) Boot 只在两种场景写 Flash：
 *      A. PREPARE_REQUEST：擦除 inactive slot，给 App 下载新包用
 *      B. COPY_REQUEST   ：把 pending_slot 拷贝到运行区
 * 4) Rollback 时，Boot 始终从 current_slot 恢复运行区。
 */

typedef void (*pFunction)(void);

/* 1MB Flash 的 F407：有效 Flash 地址范围 */
#define FLASH_BASE_ADDR            0x08000000U
#define FLASH_END_ADDR             0x08100000U

/* SRAM 地址范围，按 F407 192KB SRAM 预留 */
#define SRAM_BASE_ADDR             0x20000000U
#define SRAM_END_ADDR              0x20030000U

#define BOOT_FLASH_WAIT_GUARD      0x08000000U

/* 仅用于调试定位 */
volatile uint32_t g_boot_stage = 0U;
/* 函数功能：获取当前 Flash 状态寄存器 (SR) 中的所有错误标志位
 * 参数：无
 * 返回值：错误标志位的组合掩码
 * 说明：用于后续清除错误状态或判断擦写操作是否出错
 */
static uint32_t BootFlash_GetErrorFlags(void)
{
    uint32_t flags = 0U;
#ifdef FLASH_SR_OPERR
    flags |= FLASH_SR_OPERR;
#endif
#ifdef FLASH_SR_WRPERR
    flags |= FLASH_SR_WRPERR;
#endif
#ifdef FLASH_SR_PGAERR
    flags |= FLASH_SR_PGAERR;
#endif
#ifdef FLASH_SR_PGPERR
    flags |= FLASH_SR_PGPERR;
#endif
#ifdef FLASH_SR_PGSERR
    flags |= FLASH_SR_PGSERR;
#endif
#ifdef FLASH_SR_RDERR
    flags |= FLASH_SR_RDERR;
#endif
#ifdef FLASH_SR_EOP
    flags |= FLASH_SR_EOP;
#endif
    return flags;
}
/* 函数功能：等待 Flash 控制器忙标志位 (BSY) 清零
 * 参数：无
 * 返回值：1U = 成功等待完成，0U = 超时
 * 说明：通过 guard 计数防止死循环，超时后返回失败
 */
static uint8_t BootFlash_WaitBusy(void)
{
    volatile uint32_t guard = BOOT_FLASH_WAIT_GUARD;

    while ((FLASH->SR & FLASH_SR_BSY) != 0U)
    {
        if (guard-- == 0U)
        {
            return 0U;
        }
    }
    return 1U;
}
/* 函数功能：清除 Flash 状态寄存器中的所有错误标志
 * 参数：无
 * 返回值：无
 * 说明：在每次 Flash 操作前调用，确保状态干净
 */
static void BootFlash_ClearStatus(void)
{
    FLASH->SR = BootFlash_GetErrorFlags();
}
/* 函数功能：解锁 Flash 控制器（写入 KEY1 + KEY2）
 * 参数：无
 * 返回值：无
 * 说明：只有解锁后才能进行擦除、编程等操作
 */
static void BootFlash_Unlock(void)
{
    if ((FLASH->CR & FLASH_CR_LOCK) != 0U)
    {
        FLASH->KEYR = FLASH_KEY1;
        FLASH->KEYR = FLASH_KEY2;
    }
}
/* 函数功能：锁定 Flash 控制器
 * 参数：无
 * 返回值：无
 * 说明：操作结束后必须锁定，防止误操作
 */
static void BootFlash_Lock(void)
{
    FLASH->CR |= FLASH_CR_LOCK;
}
/* 函数功能：根据 Flash 地址返回对应的扇区号
 * 参数：addr - Flash 地址
 * 返回值：扇区编号 (FLASH_SECTOR_x)
 * 说明：F407 1MB Flash 共有 12 个扇区，地址映射固定
 */
static uint32_t BootFlash_GetSector(uint32_t addr)
{
    if      (addr < 0x08004000U) return FLASH_SECTOR_0;
    else if (addr < 0x08008000U) return FLASH_SECTOR_1;
    else if (addr < 0x0800C000U) return FLASH_SECTOR_2;
    else if (addr < 0x08010000U) return FLASH_SECTOR_3;
    else if (addr < 0x08020000U) return FLASH_SECTOR_4;
    else if (addr < 0x08040000U) return FLASH_SECTOR_5;
    else if (addr < 0x08060000U) return FLASH_SECTOR_6;
    else if (addr < 0x08080000U) return FLASH_SECTOR_7;
    else if (addr < 0x080A0000U) return FLASH_SECTOR_8;
    else if (addr < 0x080C0000U) return FLASH_SECTOR_9;
    else if (addr < 0x080E0000U) return FLASH_SECTOR_10;
    else                         return FLASH_SECTOR_11;
}
/* 函数功能：擦除指定地址范围内的所有扇区
 * 参数：
 *   start_addr - 起始地址
 *   size       - 要擦除的字节数
 * 返回值：1U = 擦除成功，0U = 失败
 * 说明：内部会自动计算需要擦除的扇区范围
 */
static uint8_t BootFlash_EraseRange(uint32_t start_addr, uint32_t size)
{
    if (size == 0U)
    {
        return 0U;
    }

    uint32_t end_addr     = start_addr + size - 1U;
    uint32_t start_sector = BootFlash_GetSector(start_addr);
    uint32_t end_sector   = BootFlash_GetSector(end_addr);

    BootFlash_Unlock();

    if (!BootFlash_WaitBusy())
    {
        BootFlash_Lock();
        return 0U;
    }

    for (uint32_t sector = start_sector; sector <= end_sector; sector++)
    {
        BootFlash_ClearStatus();

        FLASH->CR &= ~(FLASH_CR_SNB | FLASH_CR_SER | FLASH_CR_PG | FLASH_CR_PSIZE);
        FLASH->CR |= FLASH_CR_SER;
        FLASH->CR |= FLASH_CR_PSIZE_1; /* x32 */
        FLASH->CR |= (sector << FLASH_CR_SNB_Pos);
        FLASH->CR |= FLASH_CR_STRT;

        if (!BootFlash_WaitBusy())
        {
            FLASH->CR &= ~(FLASH_CR_SER | FLASH_CR_SNB);
            BootFlash_Lock();
            return 0U;
        }

        if ((FLASH->SR & BootFlash_GetErrorFlags()) != 0U)
        {
            FLASH->CR &= ~(FLASH_CR_SER | FLASH_CR_SNB);
            BootFlash_Lock();
            return 0U;
        }

        FLASH->CR &= ~(FLASH_CR_SER | FLASH_CR_SNB);
    }

    BootFlash_Lock();
    return 1U;
}
/* 函数功能：向 Flash 指定地址写入一个 32 位字
 * 参数：
 *   addr - 写入地址（必须 4 字节对齐）
 *   word - 要写入的 32 位数据
 * 返回值：1U = 写入成功，0U = 失败
 * 说明：写入后会立即校验是否写成功
 */
static uint8_t BootFlash_ProgramWord(uint32_t addr, uint32_t word)
{
    BootFlash_Unlock();

    if (!BootFlash_WaitBusy())
    {
        BootFlash_Lock();
        return 0U;
    }

    BootFlash_ClearStatus();

    FLASH->CR &= ~(FLASH_CR_SNB | FLASH_CR_SER | FLASH_CR_PSIZE);
    FLASH->CR |= FLASH_CR_PG;
    FLASH->CR |= FLASH_CR_PSIZE_1; /* x32 */

    *(__IO uint32_t *)addr = word;

    if (!BootFlash_WaitBusy())
    {
        FLASH->CR &= ~FLASH_CR_PG;
        BootFlash_Lock();
        return 0U;
    }

    FLASH->CR &= ~FLASH_CR_PG;

    if ((FLASH->SR & BootFlash_GetErrorFlags()) != 0U)
    {
        BootFlash_Lock();
        return 0U;
    }

    if (*(__IO uint32_t *)addr != word)
    {
        BootFlash_Lock();
        return 0U;
    }

    BootFlash_Lock();
    return 1U;
}
/* 函数功能：把 src_addr 处的固件拷贝到 dst_addr（运行区）
 * 参数：
 *   src_addr - 源地址（通常是 SLOT_A 或 SLOT_B）
 *   dst_addr - 目标地址（通常是 APP_RUN_ADDR）
 *   size     - 拷贝字节数（必须 4 字节对齐）
 * 返回值：1U = 拷贝成功，0U = 失败
 * 说明：内部逐字调用 BootFlash_ProgramWord
 */
static uint8_t BootFlash_CopyImage(uint32_t src_addr, uint32_t dst_addr, uint32_t size)
{
    for (uint32_t offset = 0U; offset < size; offset += 4U)
    {
        uint32_t word = 0xFFFFFFFFU;
        uint32_t remain = size - offset;
        if (remain > 4U)
        {
            remain = 4U;
        }

        memcpy(&word, (const void *)(src_addr + offset), remain);

        if (!BootFlash_ProgramWord(dst_addr + offset, word))
        {
            return 0U;
        }
    }
    return 1U;
}
/* 函数功能：获取当前不活跃的槽位（用于下载新固件）
 * 参数：param - 当前 Boot 参数结构体
 * 返回值：SLOT_A 或 SLOT_B
 */
uint8_t Boot_GetInactiveSlot(const boot_param_t *param)
{
    return (param->current_slot == SLOT_A) ? SLOT_B : SLOT_A;
}
/* 函数功能：根据槽位编号返回该槽位的 Flash 基地址
 * 参数：slot - SLOT_A 或 SLOT_B
 * 返回值：对应槽位的起始地址
 */
uint32_t Boot_GetSlotBase(uint32_t slot)
{
    return (slot == SLOT_A) ? APP_A_ADDR : APP_B_ADDR;
}
/* 函数功能：判断地址是否在 Flash 有效范围内
 * 参数：addr - 要判断的地址
 * 返回值：1U = 是 Flash 地址，0U = 不是
 */
static uint8_t Boot_IsFlashAddress(uint32_t addr)
{
    return (addr >= FLASH_BASE_ADDR) && (addr < FLASH_END_ADDR);
}
/* 函数功能：判断地址是否在 SRAM 有效范围内（用于检查栈指针）
 * 参数：addr - 要判断的地址
 * 返回值：1U = 是 SRAM 地址，0U = 不是
 */
static uint8_t Boot_IsSramAddress(uint32_t addr)
{
    return (addr >= SRAM_BASE_ADDR) && (addr < SRAM_END_ADDR);
}
/* 函数功能：检查 App 向量表是否合法
 * 参数：app_addr - App 起始地址
 * 返回值：1U = 向量表合法，0U = 非法
 * 说明：必须满足 栈指针在 SRAM、复位向量在 Flash
 */
uint8_t Boot_IsAppVectorValid(uint32_t app_addr)
{
    uint32_t sp    = *(__IO uint32_t *)app_addr;
    uint32_t entry = *(__IO uint32_t *)(app_addr + 4U);

    if (!Boot_IsSramAddress(sp))
    {
        return 0U;
    }

    if (!Boot_IsFlashAddress(entry))
    {
        return 0U;
    }

    return 1U;
}
/* 函数功能：跳转到 App 执行（Bootloader 最后一步）
 * 参数：app_addr - App 起始地址
 * 返回值：无（永不返回）
 * 说明：关闭中断、清除 NVIC、切换 VTOR 和 MSP 后跳转
 */
void Boot_JumpToApp(uint32_t app_addr)
{
    uint32_t jump_addr = *(__IO uint32_t *)(app_addr + 4U);
    pFunction app_entry = (pFunction)jump_addr;

    __disable_irq();

    SysTick->CTRL = 0U;
    SysTick->LOAD = 0U;
    SysTick->VAL  = 0U;

    for (uint32_t i = 0U; i < 8U; i++)
    {
        NVIC->ICER[i] = 0xFFFFFFFFU;
        NVIC->ICPR[i] = 0xFFFFFFFFU;
    }

    __DSB();
    __ISB();

    SCB->VTOR = app_addr;
    __set_MSP(*(__IO uint32_t *)app_addr);

    __DSB();
    __ISB();

    app_entry();
    while (1) {}
}
/* 函数功能：校验固件完整性（CRC32）
 * 参数：
 *   base_addr - 固件起始地址
 *   size      - 固件字节数
 *   crc32     - 期望的 CRC32 值
 * 返回值：1U = 校验通过，0U = 失败
 */
static uint8_t Boot_VerifyImage(uint32_t base_addr, uint32_t size, uint32_t crc32)
{
    if ((size == 0U) || (size > APP_SLOT_SIZE))
    {
        return 0U;
    }
    return (Calc_CRC32((const uint8_t *)base_addr, size) == crc32) ? 1U : 0U;
}
/* 函数功能：准备 inactive slot（擦除 + 初始化 pending 参数）
 * 参数：param - Boot 参数结构体
 * 返回值：1U = 准备成功，0U = 失败
 * 说明：升级流程第一步，由 App 下发 PREPARE_REQUEST 时调用
 */
static uint8_t Boot_PrepareSlot(boot_param_t *param)
{
   	// 获取当前不活跃的区域
    uint8_t target_slot = Boot_GetInactiveSlot(param);
    uint32_t target_base = Boot_GetSlotBase(target_slot);

    g_boot_stage = 10U;
		//擦除不活跃区域FLASH存储值
    if (!BootFlash_EraseRange(target_base, APP_SLOT_SIZE))
    {
				//擦除失败则记录失败关键词,对于更新状态记录失败
        param->last_error = BOOT_ERR_SLOT_ERASE;
        param->upgrade_state = UPGRADE_FAILED;
        (void)Param_Save(param);
        return 0U;
    }
		//否则,则该区域将要写入APP,对结构体进行操作,现在该区域PENDING操作
    param->pending_slot        = target_slot;
    param->pending_app_version = 0U;
    param->pending_app_size    = 0U;
    param->pending_app_crc32   = 0U;
    param->upgrade_state       = UPGRADE_SLOT_READY;
    param->last_error          = BOOT_ERR_NONE;

    return Param_Save(param);
}
/* 函数功能：把 pending slot 的新固件拷贝到运行区
 * 参数：param - Boot 参数结构体（会被修改）
 * 返回值：1U = 拷贝成功，0U = 失败
 * 说明：升级流程第二步，由 App 下发 COPY_REQUEST 时调用
 */
static uint8_t Boot_CopyPendingToRun(boot_param_t *param)
{
		//获取等待复制APP的区域
    uint32_t src_base = Boot_GetSlotBase(param->pending_slot);

    g_boot_stage = 20U;

    if ((param->pending_slot != SLOT_A) && (param->pending_slot != SLOT_B))
    {
        param->last_error = BOOT_ERR_PARAM;
        param->upgrade_state = UPGRADE_FAILED;
        (void)Param_Save(param);
        return 0U;
    }

    if (!Boot_VerifyImage(src_base, param->pending_app_size, param->pending_app_crc32))
    {
        param->last_error = BOOT_ERR_SLOT_CRC;
        param->upgrade_state = UPGRADE_FAILED;
        (void)Param_Save(param);
        return 0U;
    }

    g_boot_stage = 21U;
		//擦除APP运行区代码
    if (!BootFlash_EraseRange(APP_RUN_ADDR, APP_SLOT_SIZE))
    {
        param->last_error = BOOT_ERR_RUN_ERASE;
        param->upgrade_state = UPGRADE_FAILED;
        (void)Param_Save(param);
        return 0U;
    }

    g_boot_stage = 22U;
		//将其P_SLOT的代码复制到运行区
    if (!BootFlash_CopyImage(src_base, APP_RUN_ADDR, param->pending_app_size))
    {
        param->last_error = BOOT_ERR_RUN_WRITE;
        param->upgrade_state = UPGRADE_FAILED;
        (void)Param_Save(param);
        return 0U;
    }

    g_boot_stage = 23U;
		//验证复制到运行区的APP是否正确
    if (!Boot_VerifyImage(APP_RUN_ADDR, param->pending_app_size, param->pending_app_crc32))
    {
        param->last_error = BOOT_ERR_RUN_CRC;
        param->upgrade_state = UPGRADE_FAILED;
        (void)Param_Save(param);
        return 0U;
    }

    if (!Boot_IsAppVectorValid(APP_RUN_ADDR))
    {
        param->last_error = BOOT_ERR_RUN_INVALID;
        param->upgrade_state = UPGRADE_FAILED;
        (void)Param_Save(param);
        return 0U;
    }

    /* 注意：
     * current_slot / active_app_xxx 此处仍保持“旧版本”。
     * 只有新 App 运行稳定并自确认后，才把 pending -> active。
     */
    param->upgrade_state = UPGRADE_DONE;
    param->app_confirmed = 0U;
    param->boot_try_count = 1U;
    param->last_error = BOOT_ERR_NONE;

    return Param_Save(param);
}
/* 函数功能：回滚到 current_slot（上次确认成功的版本）
 * 参数：param - Boot 参数结构体（会被修改）
 * 返回值：1U = 回滚成功，0U = 失败
 * 说明：新固件试运行失败达到最大次数时触发
 */
static uint8_t Boot_RollbackToCurrent(boot_param_t *param)
{
		//读取上个版本APP程序存储区
    uint32_t src_base = Boot_GetSlotBase(param->current_slot);

    g_boot_stage = 30U;

    if ((param->current_slot != SLOT_A) && (param->current_slot != SLOT_B))
    {
        param->last_error = BOOT_ERR_PARAM;
        param->upgrade_state = UPGRADE_FAILED;
        (void)Param_Save(param);
        return 0U;
    }

    if (!Boot_VerifyImage(src_base, param->active_app_size, param->active_app_crc32))
    {
        param->last_error = BOOT_ERR_SLOT_CRC;
        param->upgrade_state = UPGRADE_FAILED;
        (void)Param_Save(param);
        return 0U;
    }

    if (!BootFlash_EraseRange(APP_RUN_ADDR, APP_SLOT_SIZE))
    {
        param->last_error = BOOT_ERR_RUN_ERASE;
        param->upgrade_state = UPGRADE_FAILED;
        (void)Param_Save(param);
        return 0U;
    }
		//将上一次成功运行的APP复制到运行区
    if (!BootFlash_CopyImage(src_base, APP_RUN_ADDR, param->active_app_size))
    {
        param->last_error = BOOT_ERR_RUN_WRITE;
        param->upgrade_state = UPGRADE_FAILED;
        (void)Param_Save(param);
        return 0U;
    }

    if (!Boot_VerifyImage(APP_RUN_ADDR, param->active_app_size, param->active_app_crc32))
    {
        param->last_error = BOOT_ERR_RUN_CRC;
        param->upgrade_state = UPGRADE_FAILED;
        (void)Param_Save(param);
        return 0U;
    }

    param->upgrade_state = UPGRADE_IDLE;
    param->app_confirmed = 1U;
    param->boot_try_count = 0U;
    param->pending_slot = param->current_slot;
    param->pending_app_version = 0U;
    param->pending_app_size = 0U;
    param->pending_app_crc32 = 0U;
    param->last_error = BOOT_ERR_NOT_CONFIRMED;

    return Param_Save(param);
}
/* 函数功能：Bootloader 主流程入口（启动后立即执行）
 * 参数：无
 * 返回值：无（正常情况下会跳转到 App，失败时进入死循环）
 * 说明：根据 upgrade_state 决定擦除、拷贝、回滚或直接跳转
 */
void Boot_Process(void)
{
    boot_param_t param;

    g_boot_stage = 1U;

    if (!Param_Load(&param))
    {
        Param_SetDefault(&param);
        (void)Param_Save(&param);
    }
		printf("Boot: Loaded state = %u (0=IDLE, 1=PREPARE_REQUEST, 4=DONE), confirmed=%u, current_slot=%u, pending_slot=%u\r\n",
           param.upgrade_state, param.app_confirmed, param.current_slot, param.pending_slot);

    g_boot_stage = 2U;

    switch (param.upgrade_state)
    {
        case UPGRADE_PREPARE_REQUEST:
        {
            if (Boot_PrepareSlot(&param) && Boot_IsAppVectorValid(APP_RUN_ADDR))
            {
                Boot_JumpToApp(APP_RUN_ADDR);
            }
            break;
        }

        case UPGRADE_COPY_REQUEST:
        {
            if (Boot_CopyPendingToRun(&param) && Boot_IsAppVectorValid(APP_RUN_ADDR))
            {
                Boot_JumpToApp(APP_RUN_ADDR);
            }
            break;
        }

        case UPGRADE_DONE:
        {
            if (param.app_confirmed == 0U)
            {
                if (param.boot_try_count >= BOOT_MAX_TRY_COUNT)
                {
                    if (Boot_RollbackToCurrent(&param) && Boot_IsAppVectorValid(APP_RUN_ADDR))
                    {
                        Boot_JumpToApp(APP_RUN_ADDR);
                    }
                }
                else
                {
                    param.boot_try_count++;
                    (void)Param_Save(&param);

                    if (Boot_IsAppVectorValid(APP_RUN_ADDR))
                    {
                        Boot_JumpToApp(APP_RUN_ADDR);
                    }
                }
            }
            break;
        }

        default:
        {
            if (Boot_IsAppVectorValid(APP_RUN_ADDR))
            {
							  printf("Jump to App...\r\n");
                Boot_JumpToApp(APP_RUN_ADDR);
            }
            break;
        }
    }

    /* 走到这里，说明没有可跳转的有效 App。
     * 你可以在这里停留在 Boot，等待串口/按键/调试命令。
     */		
		printf("No valid app in run area!\r\n");
    while (1) {
		HAL_GPIO_TogglePin(GPIOF, LED1_Pin);
		HAL_Delay(200);
      }
}
