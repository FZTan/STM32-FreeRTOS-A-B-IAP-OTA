#include "iap_task.h"
#include "iap_storage.h"
#include "iap_protocol.h"
#include "boot_param.h"
#include "main.h"

static uint32_t g_slot_base      = 0U;
static uint32_t g_upgrade_size   = 0U;
static uint32_t g_upgrade_crc32  = 0U;
static uint32_t g_upgrade_ver    = 0U;
static uint8_t  g_target_slot    = SLOT_A;
static uint32_t g_recv_offset    = 0U;
static uint8_t  g_upgrade_busy   = 0U;

static osThreadId_t iapTaskHandle;
static const osThreadAttr_t iapTaskAttr = {
    .name = "IAP_Task",
    .priority = (osPriority_t)osPriorityAboveNormal,
    .stack_size = 512 * 4
};

void IAP_Task(void *argument)
{
    (void)argument;

    for (;;)
    {
        if (g_frame_ready)
        {
            IAP_ParseFrame();
        }

        osDelay(10);
    }
}

void IAP_Task_Init(void)
{
    iapTaskHandle = osThreadNew(IAP_Task, NULL, &iapTaskAttr);
    if (iapTaskHandle == NULL)
    {
        Error_Handler();
    }
}

uint8_t IAP_BeginUpgrade(uint32_t slot_base,
                         uint32_t file_size,
                         uint32_t file_crc32,
                         uint32_t app_version,
                         uint8_t target_slot)
{
    boot_param_t param;

    if ((file_size == 0U) || (file_size > APP_SLOT_SIZE))
    {
        return 0U;
    }

    if ((target_slot != SLOT_A) && (target_slot != SLOT_B))
    {
        return 0U;
    }

    if (!Param_Load(&param))
    {
        return 0U;
    }

    if (param.upgrade_state != UPGRADE_SLOT_READY)
    {
        return 0U;
    }

    if (param.pending_slot != target_slot)
    {
        return 0U;
    }

    g_slot_base     = slot_base;
    g_upgrade_size  = file_size;
    g_upgrade_crc32 = file_crc32;
    g_upgrade_ver   = app_version;
    g_target_slot   = target_slot;
    g_recv_offset   = 0U;
    g_upgrade_busy  = 1U;

    return 1U;
}

uint8_t IAP_WriteDataChunk(uint32_t offset, const uint8_t *data, uint32_t len)
{
    if ((g_upgrade_busy == 0U) || (data == NULL) || (len == 0U))
    {
        return 0U;
    }

    if (offset != g_recv_offset)
    {
        printf("[APP] offset mismatch. expect=%lu, recv=%lu\r\n",
               (unsigned long)g_recv_offset, (unsigned long)offset);
        return 0U;
    }

    if ((offset + len) > g_upgrade_size)
    {
        printf("[APP] chunk out of range.\r\n");
        return 0U;
    }

    if (Flash_Write_Buffer(g_slot_base + offset, data, len) == 0U)
    {
        printf("[APP] flash write failed.\r\n");
        return 0U;
    }

    if (memcmp((const void *)(g_slot_base + offset), data, len) != 0)
    {
        printf("[APP] flash verify failed.\r\n");
        return 0U;
    }

    g_recv_offset += len;
    return 1U;
}

uint8_t IAP_EndUpgrade(void)
{
    boot_param_t param;
    uint32_t real_crc32;

    if (g_upgrade_busy == 0U)
    {
        return 0U;
    }

    if (g_recv_offset != g_upgrade_size)
    {
        printf("[APP] recv size mismatch.\r\n");
        return 0U;
    }

    real_crc32 = Calc_CRC32((const uint8_t *)g_slot_base, g_upgrade_size);
    if (real_crc32 != g_upgrade_crc32)
    {
        printf("[APP] crc32 mismatch. calc=0x%08lX expect=0x%08lX\r\n",
               (unsigned long)real_crc32, (unsigned long)g_upgrade_crc32);
        return 0U;
    }

    if (!Param_Load(&param))
    {
        return 0U;
    }

    param.pending_slot        = g_target_slot;
    param.pending_app_version = g_upgrade_ver;
    param.pending_app_size    = g_upgrade_size;
    param.pending_app_crc32   = g_upgrade_crc32;
    param.upgrade_state       = UPGRADE_COPY_REQUEST;
    param.app_confirmed       = 0U;
    param.boot_try_count      = 0U;
    param.last_error          = BOOT_ERR_NONE;

    if (!Param_Save(&param))
    {
        printf("[APP] Param_Save failed.\r\n");
        return 0U;
    }

    g_upgrade_busy = 0U;

    printf("[APP] image ready. pending_slot=%s\r\n",
           (g_target_slot == SLOT_A) ? "A" : "B");
    return 1U;
}

uint8_t IAP_IsBusy(void)
{
    return g_upgrade_busy;
}

uint32_t IAP_GetReceivedSize(void)
{
    return g_recv_offset;
}

uint32_t IAP_GetExpectedSize(void)
{
    return g_upgrade_size;
}

uint8_t IAP_GetTargetSlot(void)
{
    return g_target_slot;
}
