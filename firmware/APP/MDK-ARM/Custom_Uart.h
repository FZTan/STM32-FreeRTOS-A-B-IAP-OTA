#ifndef __CUSTOM_UART_H
#define __CUSTOM_UART_H

#include "stm32f4xx_hal.h"
#include <stdio.h>
#include <string.h>
#include "cmsis_os.h"
#include <stdarg.h>

void Uart_SendByte(UART_HandleTypeDef *huart, uint8_t ch);
void Uart_SendString(UART_HandleTypeDef *huart, char *str);
void Safe_Printf(const char *format, ...);
uint8_t UART_TransmitSafe(UART_HandleTypeDef *huart, const uint8_t *pData, uint16_t Size, uint32_t Timeout);
#endif
