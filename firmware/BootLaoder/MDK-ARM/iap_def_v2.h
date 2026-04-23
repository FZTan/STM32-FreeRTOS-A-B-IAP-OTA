#ifndef __IAP_DEF_V2_H
#define __IAP_DEF_V2_H

#include "stm32f4xx_hal.h"
#include <stdint.h>

/* ================= 升级状态机（Boot + App 共用） =================
 *
 * IDLE
 *   -> PREPARE_REQUEST   (App 请求 Boot 擦除“非当前槽位”)
 *   -> SLOT_READY        (Boot 已擦好目标槽，App 可以开始接收新固件到 pending_slot)
 *   -> COPY_REQUEST      (App 已把新固件写入 pending_slot，要求 Boot 拷贝到运行区)
 *   -> DONE              (Boot 已把 pending_slot 拷贝到运行区，等待新 App 自确认)
 *   -> IDLE              (新 App 自确认成功，current_slot = pending_slot)
 *
 * 若 DONE 状态下持续未确认，Boot 会按 boot_try_count 计数，
 * 超过 BOOT_MAX_TRY_COUNT 后回滚 current_slot 到运行区。
 */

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

/* 地址规划（与你当前工程保持一致） */
#define APP_RUN_ADDR               0x08020000U
#define APP_A_ADDR                 0x08060000U
#define APP_B_ADDR                 0x080A0000U
#define APP_SLOT_SIZE              0x00040000U   /* 256 KB */

#endif
