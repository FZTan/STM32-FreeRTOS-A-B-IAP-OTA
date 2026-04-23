#include "Custom_CAN_communication.h"

float arr[3];
static uint8_t can_rx_buf[12];
static uint8_t can_rx_step = 0;
volatile uint8_t can_rx_done = 0;

/*
 * 函数名：CAN_TransmitMsg
 * 描述  ：
 * 输入  ：发送报文结构体
 * 输出  : 无
 * 调用  ：外部调用
 */	 
void CAN_TransmitMsg(CAN_HandleTypeDef* hcan, float *data)
{
	CAN_TxHeaderTypeDef TxHeader;
  uint8_t i;
  uint8_t *p = (uint8_t *)data;
	uint8_t TxData[8] = {0};
	uint32_t TxMailbox;
	
	TxHeader.IDE   = CAN_ID_EXT;
	TxHeader.RTR   = CAN_RTR_DATA;
	TxHeader.DLC   = 8;
	TxHeader.TransmitGlobalTime = DISABLE;
	TxHeader.ExtId = 0x1314;
	// 第1帧：发送前8字节（两个float）
    for (i = 0; i < 8; i++)
    {
       TxData[i] = p[i];
    }
	HAL_CAN_AddTxMessage(hcan, &TxHeader, TxData, &TxMailbox);
	// 第2帧：发送后4字节（第三个float）+ 4字节补0
	for (i = 0; i < 4; i++)
	{
		TxData[i] = p[8 + i];
	}
	for (i = 4; i < 8; i++)
	{
		TxData[i] = 0;
	}
	HAL_CAN_AddTxMessage(hcan, &TxHeader, TxData, &TxMailbox);
}

/*
 * 函数名：CAN_ReceiveMsg
 * 描述  ：自定义简单协议,通过报文,将接受内容进行拼接.
 * 输入  ：发送报文结构体
 * 输出  : 拼接后数据
 * 调用  ：外部调用
 */	 
 void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *hcan)
{   
    CAN_RxHeaderTypeDef RxHeader;
    uint8_t RxData[8];
	
    if (hcan->Instance == CAN2)
    {
        HAL_CAN_GetRxMessage(hcan, CAN_RX_FIFO0, &RxHeader, RxData);
    }
	if (RxHeader.IDE == CAN_ID_EXT && RxHeader.ExtId == 0x1314)
	{
	if (can_rx_step == 0)
        {
         // 第1帧：存前8字节
         memcpy(&can_rx_buf[0], RxData, 8);
         can_rx_step = 1;
        }
        else if (can_rx_step == 1)
        {
         // 第2帧：存后4字节
         memcpy(&can_rx_buf[8], RxData, 4);
         // 拼成 float arr[3]
         memcpy(arr, can_rx_buf, 12);
         // 一组数据接收完成，复位状态
         can_rx_step = 0;
				 can_rx_done = 1;
        }	
	}
}

void CAN2_UserInit(CAN_HandleTypeDef *hcan)
{
    CAN_FilterTypeDef sFilterConfig;

    // 1. 配置过滤器
    sFilterConfig.FilterBank = 14;
    sFilterConfig.FilterMode = CAN_FILTERMODE_IDMASK;
    sFilterConfig.FilterScale = CAN_FILTERSCALE_32BIT;
    sFilterConfig.FilterIdHigh = ((((uint32_t)0x1314<<3)|CAN_ID_EXT|CAN_RTR_DATA)&0xFFFF0000)>>16;
    sFilterConfig.FilterIdLow = 0x0000;
    sFilterConfig.FilterMaskIdHigh = 0x0000;
    sFilterConfig.FilterMaskIdLow = 0x0000;
    sFilterConfig.FilterFIFOAssignment = CAN_FILTER_FIFO0;
    sFilterConfig.FilterActivation = CAN_FILTER_ENABLE;
    sFilterConfig.SlaveStartFilterBank = 14;
    HAL_CAN_ConfigFilter(hcan, &sFilterConfig);
    // 2. 启动 CAN2
    HAL_CAN_Start(hcan);
    // 3. 开启接收中断
    HAL_CAN_ActivateNotification(hcan, CAN_IT_RX_FIFO0_MSG_PENDING);
}


