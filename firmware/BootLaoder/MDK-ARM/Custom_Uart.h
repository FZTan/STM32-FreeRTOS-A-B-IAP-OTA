#ifndef __CUSTOM_UART_H
#define __CUSTOM_UART_H

#include "stm32f4xx_hal.h"
#include <stdio.h>
#include <string.h>

void Uart_SendByte(UART_HandleTypeDef *huart, uint8_t ch);
void Uart_SendString(UART_HandleTypeDef *huart, char *str);

#endif
