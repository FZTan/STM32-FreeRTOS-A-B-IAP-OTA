#include "Custom_Uart.h"


extern UART_HandleTypeDef huart1;
extern  osMutexId_t uartTxMutex;  
extern volatile uint8_t IAP_slot;
#ifdef __CC_ARM
#pragma import(__use_no_semihosting)

struct __FILE
{
    int handle;
};

FILE __stdout;
FILE __stdin;

void _sys_exit(int x)
{
    (void)x;
}
#endif

/***************** 发送1个字节 **********************/
void Uart_SendByte(UART_HandleTypeDef *huart, uint8_t ch)
{
    HAL_UART_Transmit(huart, &ch, 1, 0xFFFF);
}

/***************** 发送字符串 **********************/
void Uart_SendString(UART_HandleTypeDef *huart, char *str)
{
    while (*str != '\0')
    {
        Uart_SendByte(huart, (uint8_t)(*str));
        str++;
    }
}

/// 重定向c库函数printf到串口huart1
int fputc(int ch, FILE *f)
{
    if (IAP_slot)
    {
        return ch;   // 协议阶段直接丢弃 printf
    }

    Uart_SendByte(&huart1, (uint8_t)ch);
    return ch;
}

/// 重定向c库函数scanf到串口huart1
int fgetc(FILE *f)
{
    uint8_t ch = 0;
    HAL_UART_Receive(&huart1, &ch, 1, 0xFFFF);
    return ch;
}


/**
 * @brief  安全发送 UART 数据（带 Mutex 保护）
 */
uint8_t UART_TransmitSafe(UART_HandleTypeDef *huart, const uint8_t *pData, uint16_t Size, uint32_t Timeout)
{
    if (uartTxMutex == NULL) return 0;

    if (osMutexAcquire(uartTxMutex, osWaitForever) == osOK)
    {
        HAL_StatusTypeDef status = HAL_UART_Transmit(huart, (uint8_t*)pData, Size, Timeout);
        osMutexRelease(uartTxMutex);
        return (status == HAL_OK) ? 1U : 0U;
    }
    return 0U;
}

/**
 * @brief  带 Mutex 保护的 printf（推荐替换所有 printf）
 */
void Safe_Printf(const char *format, ...)
{
    if (uartTxMutex == NULL) return;

    if (IAP_slot) return;

    char buffer[256];
    va_list args;
    va_start(args, format);
    int len = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    if (len > 0 && len < (int)sizeof(buffer))
    {
        UART_TransmitSafe(&huart1, (uint8_t*)buffer, (uint16_t)len, 1000);
    }
}