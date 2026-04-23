#ifndef _TCPSERVER_H_
#define _TCPSERVER_H_

#include "lwip/tcp.h"
#include <stdint.h>
#include "lwip/api.h"
#include "iap_def.h"

#define TCP_ECHO_PORT 5001
#define TCP_IAP_RX_BUF_SIZE 1024

//定义TCP结构体
typedef struct
{
    struct netconn *conn;
    uint8_t  rx_buf[TCP_IAP_RX_BUF_SIZE];
    uint16_t rx_len;
} iap_tcp_session_t;

void StartTcpIapTask(void *argument);

#endif
