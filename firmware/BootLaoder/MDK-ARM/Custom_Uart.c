#include "Custom_Uart.h"

extern UART_HandleTypeDef huart1;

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
