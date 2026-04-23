#ifndef __IAP_PROTOCOL_H
#define __IAP_PROTOCOL_H

#include "Custom_Uart.h"
#include "iap_storage.h"
#include "iap_task.h"
#include "boot_param.h"
#include "cmsis_os.h"
#include "app_confirm.h"
#include "lwip/tcp.h"

typedef enum
{
    IAP_LINK_UART = 0,
    IAP_LINK_TCP  = 1,
    IAP_LINK_WIFI = 2
} iap_link_type_t;
/*
返回值：uint8_t（通常用来返回发送结果，比如 0=成功，1=失败等）
参数：
void *ctx：上下文指针（每个链路自己需要的东西，比如 UART 句柄、TCP pcb、WiFi 句柄等）
const uint8_t *data：要发送的数据缓冲区
uint16_t len：数据长度
*/
typedef struct
{
    iap_link_type_t type;
    void *ctx;
    uint8_t (*send)(void *ctx, const uint8_t *data, uint16_t len);
} iap_link_t;

void IAP_Protocol_StartReceive(void);
void IAP_Protocol_RxCpltCallback(UART_HandleTypeDef *huart);

void IAP_ProcessFrame(const iap_link_t *link, const uint8_t *frame, uint16_t frame_len);

void IAP_ParseFrame(void);

extern uint8_t  g_rx_buffer[IAP_MAX_FRAME_LEN];
extern uint16_t g_rx_len;
extern volatile uint8_t g_frame_ready;

#endif
