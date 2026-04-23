#include "iap_protocol.h"
#include "tcpserver.h"
#include <string.h>
#include <stdio.h>

uint8_t  g_rx_buffer[IAP_MAX_FRAME_LEN];
uint16_t g_rx_len = 0U;
volatile uint8_t g_frame_ready = 0U;
extern volatile uint8_t IAP_slot;
extern osThreadId_t CanFlashTaskHandle;


volatile uint32_t g_prepare_stage = 0;
volatile uint32_t g_prepare_ret   = 0;


typedef enum
{
    RX_STAGE_HEAD = 0,
    RX_STAGE_BODY
} iap_rx_stage_t;

static iap_rx_stage_t s_rx_stage = RX_STAGE_HEAD;
static uint8_t  s_rx_header[4];
static uint8_t  s_rx_body[IAP_MAX_FRAME_LEN];
static uint16_t s_expected_body_len = 0U;

//初始化结构体const指针,防止修改
static const iap_link_t g_uart_link = {
    .type = IAP_LINK_UART,
    .ctx  = &huart1,
    .send = NULL
};

//为 UART 实现一个 send 函数
static uint8_t IAP_UART_Send(void *ctx, const uint8_t *data, uint16_t len)
{
    UART_HandleTypeDef *huart = (UART_HandleTypeDef *)ctx;
    return UART_TransmitSafe(huart, data, len, 1000);
}

/*读取两个字节*/
static uint16_t IAP_ReadU16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
/*读取四字节*/
static uint32_t IAP_ReadU32(const uint8_t *p)
{
    return  (uint32_t)p[0]
          | ((uint32_t)p[1] << 8)
          | ((uint32_t)p[2] << 16)
          | ((uint32_t)p[3] << 24);
}
/*写入两个字节*/
static void IAP_WriteU16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}
/*写入四字节*/
static void IAP_WriteU32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}
/*16位的CRC校验码*/
static uint16_t CRC16_Modbus(const uint8_t *buf, uint16_t len)
{
    uint16_t crc = 0xFFFFU;

    for (uint16_t pos = 0; pos < len; pos++)
    {
        crc ^= (uint16_t)buf[pos];
        for (uint8_t i = 0; i < 8U; i++)
        {
            if (crc & 0x0001U)
            {
                crc >>= 1;
                crc ^= 0xA001U;
            }
            else
            {
                crc >>= 1;
            }
        }
    }

    return crc;
}
//构成CMD命令发送帧,格式为CMD+LEN+DATA+填充位+CRC16
static uint16_t IAP_BuildFrame(uint16_t cmd, const uint8_t *data, uint16_t data_len, uint8_t *out)
{
    IAP_WriteU16(&out[0], cmd);
    IAP_WriteU16(&out[2], data_len);

    if ((data != NULL) && (data_len > 0U))
    {
        memcpy(&out[4], data, data_len);
    }

    memset(&out[4 + data_len], 0, 4U);

    {
        uint16_t crc = CRC16_Modbus(out, (uint16_t)(8U + data_len));
        IAP_WriteU16(&out[8 + data_len], crc);
    }

    return (uint16_t)(10U + data_len);
}
//发送帧
static void IAP_SendFrame(uint16_t cmd, const uint8_t *data, uint16_t data_len)
{
    uint8_t tx[64];
    uint16_t len = IAP_BuildFrame(cmd, data, data_len, tx);
    UART_TransmitSafe(&huart1, tx, len, 1000);
}
/*
发送帧扩展接口
// 1. 为 UART 实现一个 send 函数
static uint8_t uart_send(void *ctx, const uint8_t *data, uint16_t len)
{
    UART_HandleTypeDef *huart = (UART_HandleTypeDef *)ctx;
    return (HAL_UART_Transmit(huart, (uint8_t*)data, len, 100) == HAL_OK) ? 0 : 1;
}

// 2. 初始化结构体
iap_link_t uart_link = {
    .type = IAP_LINK_UART,
    .ctx  = &huart1,           // 把 UART 句柄放进去
    .send = uart_send          // 把函数指针指向上面实现的函数
};

// 3. 上层统一调用
iap_link_t *link = &uart_link;
link->send(link->ctx, data, len);   // 实际调用的是 uart_send
uint8_t ret = link->send(link->ctx, data, len);   // ← 这里实际调用 uart_send
*/
static void IAP_SendFrameEx(const iap_link_t *link, uint16_t cmd, const uint8_t *data, uint16_t data_len)
{
    uint8_t tx[64];
    uint16_t len = IAP_BuildFrame(cmd, data, data_len, tx);

    if ((link != NULL) && (link->send != NULL))
    {
        link->send(link->ctx, tx, len); //调用uart_send(link->ctx, tx, len);
    }
}
//ACK应答基础函数
static void IAP_SendAck(uint16_t cmd, uint32_t result, uint32_t value0, uint32_t value1)
{
    uint8_t payload[12];
    IAP_WriteU32(&payload[0], result);
    IAP_WriteU32(&payload[4], value0);
    IAP_WriteU32(&payload[8], value1);
    IAP_SendFrame(cmd, payload, sizeof(payload));
}

//ACK应答扩展接口,本质上就是通过定义不同的结构体,来实现调用不同的接口实现
static void IAP_SendAckEx(const iap_link_t *link, uint16_t cmd, uint32_t result, uint32_t value0, uint32_t value1)
{
    uint8_t payload[12];
    IAP_WriteU32(&payload[0], result);
    IAP_WriteU32(&payload[4], value0);
    IAP_WriteU32(&payload[8], value1);
    IAP_SendFrameEx(link, cmd, payload, sizeof(payload));
}

static void IAP_EnterSilent(void)
{
    IAP_slot = 1U;
}

static void IAP_ExitSilent(void)
{
    if (!IAP_IsBusy())
    {
        IAP_slot = 0U;
    }
}
//请求升级准备以及重启
static uint8_t IAP_RequestPrepareAndReboot(uint32_t version,
                                           uint32_t size,
                                           uint32_t crc32,
                                           uint8_t *target_slot)
{
    boot_param_t param;
	
    (void)version;
    (void)size;
    (void)crc32;
		//读取结构体相关参数，获取当前系统运行状态
	
    if (!Param_Load(&param))
    {
				//若参数加载不正确，则初始化
        Param_SetDefault(&param);
    }
		//若参数中表示当前APP更新状态为回滚(将上一次稳定APPcopy到运行区)或更新失败，继续不退出
    if (param.upgrade_state != UPGRADE_IDLE && param.upgrade_state != UPGRADE_FAILED)
    {
        return 0U;
    }
		//获取非活跃槽位
    *target_slot = IAP_GetInactiveSlot(&param);

    param.pending_slot        = *target_slot;	//这时候等待更新区域变为未激活区域
    param.pending_app_version = 0U;						//没有待更新的APP版本
    param.pending_app_size    = 0U;
    param.pending_app_crc32   = 0U;
    param.upgrade_state       = UPGRADE_PREPARE_REQUEST; //重新扽等待请求
    param.app_confirmed       = 1U;
    param.boot_try_count      = 0U;
    param.last_error          = BOOT_ERR_NONE;
		g_prepare_stage = 6;
		if (CanFlashTaskHandle != NULL)
    {
        osThreadSuspend(CanFlashTaskHandle);
    }
    g_prepare_ret = Param_Save(&param);
		if (CanFlashTaskHandle != NULL)
    {
        osThreadResume(CanFlashTaskHandle);
    }

    g_prepare_stage = 7;
    return (uint8_t)g_prepare_ret;
}
//接收帧头
void IAP_Protocol_StartReceive(void)
{
    s_rx_stage = RX_STAGE_HEAD;
    s_expected_body_len = 0U;
    g_rx_len = 0U;
    g_frame_ready = 0U;
		//开启中断
    HAL_UART_Receive_IT(&huart1, s_rx_header, 4);
}

//UART中断回调的函数
void IAP_Protocol_RxCpltCallback(UART_HandleTypeDef *huart)
{
    if (huart->Instance != USART1)
    {
        return;
    }

    if (s_rx_stage == RX_STAGE_HEAD)
    {
        uint16_t cmd = IAP_ReadU16(&s_rx_header[0]);
        uint16_t data_len = IAP_ReadU16(&s_rx_header[2]);

        if (data_len > IAP_MAX_DATA_LEN)
        {
            s_rx_stage = RX_STAGE_HEAD;
            HAL_UART_Receive_IT(&huart1, s_rx_header, 4);
            return;
        }

        if (cmd == CMD_QUERY_INFO ||
            cmd == CMD_START_UPGRADE ||
            cmd == CMD_SEND_DATA ||
            cmd == CMD_END_UPGRADE ||
            cmd == CMD_QUERY_STATUS ||
            cmd == CMD_RESET_DEVICE)
        {   
						//不论接收什么样的命令,其余需要使用UART1通讯通道的任务停止,防止抢占
            IAP_EnterSilent();
        }

        memcpy(g_rx_buffer, s_rx_header, 4);
        s_expected_body_len = (uint16_t)(data_len + 6U);
        s_rx_stage = RX_STAGE_BODY;
        HAL_UART_Receive_IT(&huart1, s_rx_body, s_expected_body_len);
    }
    else
    {
        memcpy(&g_rx_buffer[4], s_rx_body, s_expected_body_len);
        g_rx_len = (uint16_t)(4U + s_expected_body_len);
        g_frame_ready = 1U;
        s_rx_stage = RX_STAGE_HEAD;
        HAL_UART_Receive_IT(&huart1, s_rx_header, 4);
    }
}
//解析CMD,返回相对的ACK以及执行动作
void IAP_ParseFrame(void)
{
	 //这里规定了IAP_ParseFrame函数中实现接受的是uart通讯
    static const iap_link_t uart_link = {
        .type = IAP_LINK_UART,
        .ctx  = &huart1,
        .send = IAP_UART_Send
    };

    if (!g_frame_ready)
    {
        return;
    }

    g_frame_ready = 0U;
    IAP_ProcessFrame(&uart_link, g_rx_buffer, g_rx_len);
}

//通用接口,通过传入的不同的const iap_link_t *link来实现
void IAP_ProcessFrame(const iap_link_t *link, const uint8_t *frame, uint16_t frame_len)
{
    uint16_t cmd;
    uint16_t data_len;
    uint16_t total;
    uint16_t recv_crc;
    uint16_t calc_crc;
    const uint8_t *data;

    if (frame_len < IAP_FRAME_FIXED_SIZE)
    {
        IAP_ExitSilent();
        return;
    }

    cmd      = IAP_ReadU16(&frame[0]);
    data_len = IAP_ReadU16(&frame[2]);
    total    = (uint16_t)(10U + data_len);

    if (frame_len != total)
    {
        IAP_SendAckEx(link, cmd, IAP_ERR_LEN, frame_len, total);
        IAP_ExitSilent();
        return;
    }

    recv_crc = IAP_ReadU16(&frame[8 + data_len]);
    calc_crc = CRC16_Modbus(frame, (uint16_t)(8U + data_len));
    if (recv_crc != calc_crc)
    {
        IAP_SendAckEx(link, cmd, IAP_ERR_CRC16, recv_crc, calc_crc);
        IAP_ExitSilent();
        return;
    }

    data = &frame[4];

    switch (cmd)
    {
        case CMD_QUERY_INFO:
        {
            boot_param_t param;
            uint8_t payload[16];

            if (!Param_Load(&param))
            {
                Param_SetDefault(&param);
            }

            IAP_WriteU32(&payload[0], param.active_app_version);
            IAP_WriteU32(&payload[4], param.current_slot);
            IAP_WriteU32(&payload[8], param.upgrade_state);
            IAP_WriteU32(&payload[12], APP_SLOT_SIZE);
            IAP_SendFrameEx(link, CMD_QUERY_INFO, payload, sizeof(payload));
            break;
        }

        case CMD_START_UPGRADE:
        {
            uint32_t version;
            uint32_t size;
            uint32_t crc32;
            boot_param_t param;
            uint8_t target_slot;
            uint32_t slot_base;

            if (data_len != 12U)
            {
                IAP_SendAckEx(link, cmd, IAP_ERR_LEN, data_len, 12U);
                break;
            }

            version = IAP_ReadU32(&data[0]);
            size    = IAP_ReadU32(&data[4]);
            crc32   = IAP_ReadU32(&data[8]);

            if (!Param_Load(&param))
            {
                Param_SetDefault(&param);
            }

            if (param.upgrade_state == UPGRADE_SLOT_READY)
            {
                target_slot = (uint8_t)param.pending_slot;
                slot_base   = IAP_GetSlotBase(target_slot);

                if (IAP_BeginUpgrade(slot_base, size, crc32, version, target_slot))
                {
                    if (CanFlashTaskHandle != NULL)
                    {
                        osThreadSuspend(CanFlashTaskHandle);
                    }
                    IAP_SendAckEx(link, cmd, IAP_OK, target_slot, slot_base);
                }
                else
                {
                    IAP_SendAckEx(link, cmd, IAP_ERR_STATE, param.upgrade_state, param.pending_slot);
                }
            }
            else if (param.upgrade_state == UPGRADE_IDLE || param.upgrade_state == UPGRADE_FAILED)
            {
                if (IAP_RequestPrepareAndReboot(version, size, crc32, &target_slot))
                {
                    IAP_SendAckEx(link, cmd, IAP_ACK_PREPARE, target_slot, 0U);
                    osDelay(50);
                    NVIC_SystemReset();
                }
                else
                {
                    IAP_SendAckEx(link, cmd, IAP_ERR_STATE, param.upgrade_state, 0U);
                }
            }
            else
            {
                IAP_SendAckEx(link, cmd, IAP_ERR_STATE, param.upgrade_state, param.pending_slot);
            }
            break;
        }

        case CMD_SEND_DATA:
        {
            uint32_t offset;
            uint32_t chunk_len;

            if (data_len < 4U)
            {
                IAP_SendAckEx(link, cmd, IAP_ERR_LEN, data_len, 4U);
                break;
            }

            offset = IAP_ReadU32(&data[0]);
            chunk_len = (uint32_t)data_len - 4U;

            if (!IAP_IsBusy())
            {
                IAP_SendAckEx(link, cmd, IAP_ERR_STATE, 0U, 0U);
                break;
            }

            if (IAP_WriteDataChunk(offset, &data[4], chunk_len))
            {
                IAP_SendAckEx(link, cmd, IAP_OK, IAP_GetReceivedSize(), IAP_GetExpectedSize());
            }
            else
            {
                IAP_SendAckEx(link, cmd, IAP_ERR_FLASH, offset, chunk_len);
            }
            break;
        }

        case CMD_END_UPGRADE:
        {
            if (data_len != 0U)
            {
                IAP_SendAckEx(link, cmd, IAP_ERR_LEN, data_len, 0U);
                break;
            }

            if (IAP_EndUpgrade())
            {
                IAP_SendAckEx(link, cmd, IAP_OK, IAP_GetTargetSlot(), 0U);
                osDelay(50);
                NVIC_SystemReset();
            }
            else
            {
                IAP_SendAckEx(link, cmd, IAP_ERR_CRC32, IAP_GetReceivedSize(), IAP_GetExpectedSize());
            }
            break;
        }

        case CMD_QUERY_STATUS:
        {
            uint8_t payload[24];
            IAP_WriteU32(&payload[0], IAP_IsBusy());
            IAP_WriteU32(&payload[4], IAP_GetReceivedSize());
            IAP_WriteU32(&payload[8], IAP_GetExpectedSize());
            IAP_WriteU32(&payload[12], IAP_GetTargetSlot());
            IAP_WriteU32(&payload[16], g_prepare_stage);
            IAP_WriteU32(&payload[20], g_prepare_ret);
            IAP_SendFrameEx(link, CMD_QUERY_STATUS, payload, sizeof(payload));
            break;
        }

        case CMD_RESET_DEVICE:
        {
            IAP_SendAckEx(link, cmd, IAP_OK, 0U, 0U);
            osDelay(50);
            NVIC_SystemReset();
            break;
        }

        default:
        {
            IAP_SendAckEx(link, cmd, IAP_ERR_CMD, cmd, 0U);
            IAP_ExitSilent();
            break;
        }
    }
}
