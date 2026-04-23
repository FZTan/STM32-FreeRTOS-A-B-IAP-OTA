#ifndef __Custom_CAN_communication_H
#define __Custom_CAN_communication_H

#include <stdio.h>
#include <string.h>
#include "stm32f4xx_hal.h"

extern float arr[3];
extern volatile uint8_t can_rx_done;

void CAN_TransmitMsg(CAN_HandleTypeDef* hcan, float *data);
void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *hcan);
void CAN2_UserInit(CAN_HandleTypeDef *hcan);

#endif /* __Custom_CAN_communication_H */
