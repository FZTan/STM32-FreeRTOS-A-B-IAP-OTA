#include "tcpserver.h"
#include "lwip/netif.h"
#include "lwip/ip.h"
#include "lwip/tcp.h"
#include "lwip/init.h"
#include "netif/etharp.h"
#include "lwip/udp.h"
#include "lwip/pbuf.h"
#include <stdio.h>
#include <string.h>
#include "iap_protocol.h"
#include "cmsis_os.h"

static iap_tcp_session_t g_tcp_session;

extern osSemaphoreId_t lwipReadySemHandle;

volatile uint32_t g_tcp_dbg_stage = 0;
volatile int32_t  g_tcp_dbg_err   = 0;

static uint16_t IAP_ReadU16_TCP(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}


/* Netconn 版本的发送函数，挂到 iap_link_t.send 上 */
static uint8_t IAP_TCP_LinkSend(void *ctx, const uint8_t *data, uint16_t len)
{
    struct netconn *conn = (struct netconn *)ctx;
    if (conn == NULL) return 0U;

    err_t err = netconn_write(conn, data, len, NETCONN_COPY);
    return (err == ERR_OK) ? 1U : 0U;
}


static void tcp_iap_try_parse(iap_tcp_session_t *session)
{
    static const uint16_t valid_cmds[] = {
        CMD_QUERY_INFO,
        CMD_START_UPGRADE,
        CMD_SEND_DATA,
        CMD_END_UPGRADE,
        CMD_QUERY_STATUS,
        CMD_RESET_DEVICE
    };

    while (session->rx_len >= 4U)
    {
        uint16_t cmd  = IAP_ReadU16_TCP(&session->rx_buf[0]);
        uint16_t dlen = IAP_ReadU16_TCP(&session->rx_buf[2]);
        uint16_t total = (uint16_t)(10U + dlen);
        uint8_t cmd_ok = 0U;

			  // 匹配指令,若匹配成功,则 cmd_ok = 1U
        for (uint32_t i = 0; i < sizeof(valid_cmds)/sizeof(valid_cmds[0]); i++)
        {
            if (cmd == valid_cmds[i])
            {
                cmd_ok = 1U;
                break;
            }
        }
				/*
				若未能成功匹配到帧头,则需要对接受到的数据,逐一丢弃两字节的来找到帧头
				流式协议同步机制
				*/
				//当前缓冲区开头不是一个合法的帧起始位置（可能是垃圾数据、上次残留、或者 TCP 字节流错位）
        if ((!cmd_ok) || (dlen > IAP_MAX_DATA_LEN))
        {
					  //丢弃最前面的 1 个字节，把后面的所有数据往前挪 1 位（memmove），rx_len 减 1，
					  //然后 continue 回到 while 循环开头，再用新的第 1 个字节重新尝试解析。
            memmove(&session->rx_buf[0], &session->rx_buf[1], session->rx_len - 1U);
            session->rx_len -= 1U;
            continue;
        }

				//判断当前是否收到了一帧完整的帧,
				//如果缓冲区里现有的数据还不够一帧，就直接 break 跳出 while 循环，
				//等待下一次 tcpecho_recv 回调再送来更多数据。
        if (session->rx_len < total)
        {
            break;
        }

        iap_link_t tcp_link = {
            .type = IAP_LINK_TCP,
            .ctx  = session->conn,
            .send = IAP_TCP_LinkSend
        };

        // 调用接口
        IAP_ProcessFrame(&tcp_link, session->rx_buf, total);
				//IAP_ProcessFrame 当前这帧（从 rx_buf[0] 开始，长度 total）处理结束
				//此时缓冲区里可能还有“粘包”或“下一帧的部分数据”rx_len > total
				//把已处理的 total 字节移除

        if (session->rx_len > total)
        {
					  // 用 memmove 把 rx_buf[total] 之后的所有剩余数据，整体往前搬到 rx_buf[0] 的位置
            memmove(&session->rx_buf[0], &session->rx_buf[total], session->rx_len - total);
        }
				// 让缓冲区长度更新为“只剩下未处理的数据”
        session->rx_len -= total;
    }
}

void StartTcpIapTask(void *argument)
{
	  g_tcp_dbg_stage = 1;   // 任务入口已到
	  osStatus_t sem_ret = osSemaphoreAcquire(lwipReadySemHandle, osWaitForever);
    g_tcp_dbg_err = sem_ret;
    g_tcp_dbg_stage = 2;   // 已经过了 acquire
		printf("[TCP] LWIP ready, start netconn server\r\n");
	
    struct netconn *listener = NULL;
    struct netconn *newconn  = NULL;
    struct netbuf  *buf      = NULL;
    err_t err;

    iap_tcp_session_t *session = &g_tcp_session;

    memset(session, 0, sizeof(*session));

		// 监听 netconn_new 创建一个TCP 类型的 netconn 对象，相当于创建一个 TCP socket
    g_tcp_dbg_stage = 3;
		listener = netconn_new(NETCONN_TCP);
    if (listener == NULL)
    {
			  g_tcp_dbg_err = -101;
        printf("[TCP] netconn_new failed\r\n");
        for(;;) osDelay(1000);
    }
		// 连接(绑定)
    err = netconn_bind(listener, IP_ADDR_ANY, TCP_ECHO_PORT);
    if (err != ERR_OK)
    {
        printf("[TCP] netconn_bind failed: %d\r\n", err);
        netconn_delete(listener);
        for(;;) osDelay(1000);
    }

		// netconn_listen：把 listener 切换到监听模式，开始等待客户端连接。
    err = netconn_listen(listener);
    if (err != ERR_OK)
    {
        printf("[TCP] netconn_listen failed: %d\r\n", err);
        netconn_delete(listener);
        for(;;) osDelay(1000);
    }

    printf("[TCP] IAP server listen on port %d\r\n", TCP_ECHO_PORT);

		// 等待客户端连接
    for (;;)
    {
        newconn = NULL;
				// 阻塞等待客户端连接。一旦有客户端连上来，就返回一个新的 newconn
        err = netconn_accept(listener, &newconn);
        if (err != ERR_OK || newconn == NULL)
        {
            osDelay(50);
            continue;
        }

        printf("[TCP] client connected\r\n");

				// 初始化本次连接的 session + 设置接收超时
        memset(session, 0, sizeof(*session));
        session->conn = newconn;

        /* 1 秒接收超时：超时不关连接，只是继续等 */
        //netconn_set_recvtimeout(newconn, 1000);

        while (1)
        {
            buf = NULL;
						// 接收数据
            err = netconn_recv(newconn, &buf);

            if (err == ERR_TIMEOUT)
            {
                continue;   // 只是没数据，不代表断开
            }

            if (err != ERR_OK)
            {
                printf("[TCP] recv error: %d\r\n", err);
                break;
            }

            do
            {
                void *data;
                u16_t len;

								// 从 netbuf 中取出实际数据指针 data 和长度 len
                netbuf_data(buf, &data, &len);

                if ((uint32_t)session->rx_len + len > TCP_IAP_RX_BUF_SIZE)
                {
                    session->rx_len = 0U;
                    printf("[TCP] rx overflow, drop\r\n");
                    break;
                }

                memcpy(&session->rx_buf[session->rx_len], data, len);
                session->rx_len += len;

                tcp_iap_try_parse(session);

            } while (netbuf_next(buf) >= 0);

            netbuf_delete(buf);
            buf = NULL;
        }
				// 客户端断开后的清理
        printf("[TCP] client disconnected\r\n");

        session->conn = NULL;

        if (buf != NULL)
        {
            netbuf_delete(buf);
            buf = NULL;
        }

        netconn_close(newconn);
        netconn_delete(newconn);
        newconn = NULL;
    }
}