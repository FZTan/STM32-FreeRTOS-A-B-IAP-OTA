#ifndef __IAP_DEF_H
#define __IAP_DEF_H

#include "stm32f4xx_hal.h"
#include <stdint.h>

/* ================= 升级状态机（Boot + App 共用） ================= */
#define UPGRADE_IDLE               0U
#define UPGRADE_PREPARE_REQUEST    1U
#define UPGRADE_SLOT_READY         2U
#define UPGRADE_COPY_REQUEST       3U
#define UPGRADE_DONE               4U
#define UPGRADE_FAILED             5U
#define UPGRADE_ROLLBACK           6U


#define SLOT_A                     0U
#define SLOT_B                     1U

#define BOOT_MAX_TRY_COUNT         3U

/* Boot last_error */
#define BOOT_ERR_NONE              0U
#define BOOT_ERR_PARAM             1U
#define BOOT_ERR_SLOT_ERASE        2U
#define BOOT_ERR_SLOT_CRC          3U
#define BOOT_ERR_RUN_ERASE         4U
#define BOOT_ERR_RUN_WRITE         5U
#define BOOT_ERR_RUN_CRC           6U
#define BOOT_ERR_NOT_CONFIRMED     7U
#define BOOT_ERR_RUN_INVALID       8U

/* IAP 协议命令 */
#define CMD_QUERY_INFO             0x0001U
#define CMD_START_UPGRADE          0x0002U
#define CMD_SEND_DATA              0x0003U
#define CMD_END_UPGRADE            0x0004U
#define CMD_QUERY_STATUS           0x0005U
#define CMD_RESET_DEVICE           0x0006U

/* 协议参数 */
#define IAP_FRAME_FIXED_SIZE       10U
#define IAP_MAX_DATA_LEN           1000U
#define IAP_MAX_FRAME_LEN          (IAP_MAX_DATA_LEN + IAP_FRAME_FIXED_SIZE)

/* ACK / 错误码 */
#define IAP_OK                     0U
#define IAP_ACK_PREPARE            100U   /* 已写入 PREPARE_REQUEST，设备将重启，由 Boot 擦空闲槽 */

#define IAP_ERR_LEN                1U
#define IAP_ERR_CRC16              2U
#define IAP_ERR_PARAM              3U
#define IAP_ERR_STATE              4U
#define IAP_ERR_FLASH              5U
#define IAP_ERR_RANGE              6U
#define IAP_ERR_CRC32              7U
#define IAP_ERR_CMD                8U

/* 地址规划 */
#define APP_RUN_ADDR               0x08020000U
#define APP_A_ADDR                 0x08060000U
#define APP_B_ADDR                 0x080A0000U
#define APP_SLOT_SIZE              0x00040000U   /* 256 KB */

extern UART_HandleTypeDef huart1;

#endif
#ifndef __IAP_DEF_H
#define __IAP_DEF_H

#include "stm32f4xx_hal.h"
#include <stdint.h>

/* ================= 升级状态机（Boot + App 共用） ================= */
#define UPGRADE_IDLE               0U
#define UPGRADE_PREPARE_REQUEST    1U
#define UPGRADE_SLOT_READY         2U
#define UPGRADE_COPY_REQUEST       3U
#define UPGRADE_DONE               4U
#define UPGRADE_FAILED             5U
#define UPGRADE_ROLLBACK           6U

#define SLOT_A                     0U
#define SLOT_B                     1U

#define BOOT_MAX_TRY_COUNT         3U

/* Boot last_error */
#define BOOT_ERR_NONE              0U
#define BOOT_ERR_PARAM             1U
#define BOOT_ERR_SLOT_ERASE        2U
#define BOOT_ERR_SLOT_CRC          3U
#define BOOT_ERR_RUN_ERASE         4U
#define BOOT_ERR_RUN_WRITE         5U
#define BOOT_ERR_RUN_CRC           6U
#define BOOT_ERR_NOT_CONFIRMED     7U
#define BOOT_ERR_RUN_INVALID       8U

/* IAP 协议命令 */
#define CMD_QUERY_INFO             0x0001U
#define CMD_START_UPGRADE          0x0002U
#define CMD_SEND_DATA              0x0003U
#define CMD_END_UPGRADE            0x0004U
#define CMD_QUERY_STATUS           0x0005U
#define CMD_RESET_DEVICE           0x0006U

/* 协议参数 */
#define IAP_FRAME_FIXED_SIZE       10U
#define IAP_MAX_DATA_LEN           1000U
#define IAP_MAX_FRAME_LEN          (IAP_MAX_DATA_LEN + IAP_FRAME_FIXED_SIZE)

/* ACK / 错误码 */
#define IAP_OK                     0U
#define IAP_ACK_PREPARE            100U   /* 已写入 PREPARE_REQUEST，设备将重启，由 Boot 擦空闲槽 */

#define IAP_ERR_LEN                1U
#define IAP_ERR_CRC16              2U
#define IAP_ERR_PARAM              3U
#define IAP_ERR_STATE              4U
#define IAP_ERR_FLASH              5U
#define IAP_ERR_RANGE              6U
#define IAP_ERR_CRC32              7U
#define IAP_ERR_CMD                8U

/* 地址规划 */
#define APP_RUN_ADDR               0x08020000U
#define APP_A_ADDR                 0x08060000U
#define APP_B_ADDR                 0x080A0000U
#define APP_SLOT_SIZE              0x00040000U   /* 256 KB */

extern UART_HandleTypeDef huart1;

#endif
