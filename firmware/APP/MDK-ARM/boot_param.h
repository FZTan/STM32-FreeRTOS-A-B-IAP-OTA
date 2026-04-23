#ifndef __BOOT_PARAM_H
#define __BOOT_PARAM_H

#include "stm32f4xx_hal.h"
#include "cmsis_os.h"
#include <stdint.h>
#include <string.h>
#include <stdio.h>

#define PARAM_ADDR              0x08010000U
#define PARAM_MAGIC             0x5A5AA5A5U
#define PARAM_STRUCT_VERSION    0x00020000U

typedef struct
{
    uint32_t magic;              // 魔术字（Magic Number），用于验证参数块是否有效
    uint32_t struct_version;     // 本结构体的版本号（便于未来升级结构体时兼容）

    /* 当前“已确认有效”的镜像信息（与 current_slot 对应） */
    uint32_t active_app_version; // 当前正在使用的、已确认安全的应用程序版本号
    uint32_t active_app_size;    // 当前激活应用程序的固件大小（字节）
    uint32_t active_app_crc32;   // 当前激活应用程序的 CRC32 校验值（完整性验证）

    /* 当前“待切换/待验证”的镜像信息（与 pending_slot 对应） */
    uint32_t pending_app_version; // 待升级/待试运行的新应用程序版本号
    uint32_t pending_app_size;    // 待升级新固件的大小（字节）
    uint32_t pending_app_crc32;   // 待升级新固件的 CRC32 校验值

    uint32_t current_slot;       // 最后一次“确认成功”正在运行的槽位（通常 0 或 1）
    uint32_t pending_slot;       // 当前待切换/待验证的槽位（升级目标槽位）

    uint32_t upgrade_state;      // 升级状态机（UPGRADE_xxx 枚举值），记录当前升级阶段
    uint32_t boot_try_count;     // 新镜像未确认时的 Boot 尝试次数（防死循环回滚用）
    uint32_t app_confirmed;      // 应用程序确认标志：1=已确认安全可永久使用，0=待用户/看门狗确认
    uint32_t last_error;         // 上一次升级/启动失败的错误码（BOOT_ERR_xxx）

    uint32_t reserved[16];       // 保留字段，留给以后扩展
    uint32_t params_crc32;       // 整个 boot_param_t 结构体的 CRC32 校验值（防止参数块损坏）
} boot_param_t;


uint8_t Param_Save(boot_param_t *param);
uint8_t Param_Load(boot_param_t *param);
void Param_SetDefault(boot_param_t *param);
uint32_t Calc_CRC32(const uint8_t *buf, uint32_t len);
#endif
