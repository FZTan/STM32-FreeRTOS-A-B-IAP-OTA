# STM32 FreeRTOS IAP/OTA 远程升级核心模块

![STM32](https://img.shields.io/badge/MCU-STM32F407-blue) ![FreeRTOS](https://img.shields.io/badge/RTOS-FreeRTOS-green) ![IAP/OTA](https://img.shields.io/badge/IAP%2FOTA-A%2FB%20Backup-orange) ![Python](https://img.shields.io/badge/Host-Python%20Tkinter-yellow) ![lwIP](https://img.shields.io/badge/Network-lwIP%20TCP-lightgrey) ![CAN](https://img.shields.io/badge/Bus-CAN-critical) ![SPI Flash](https://img.shields.io/badge/Storage-W25Q128-success) ![CRC16](https://img.shields.io/badge/CRC-CRC16%2FCRC32-informational)

> 基于 STM32F407 + FreeRTOS 的 IAP/OTA 远程升级核心实现：Bootloader 跳转、A/B 双备份、升级确认、超时回滚、自定义类 Modbus 协议与 Python GUI 上位机完整闭环。

## 🚀 项目简介

本项目实现了一套面向嵌入式产品的远程固件升级核心链路，包含独立 Bootloader 工程与 FreeRTOS App 工程。Boot 负责启动判定、A/B 槽位管理、镜像复制、CRC32 校验与防 brick 回滚；App 负责接收 UART/TCP 升级帧、写入备用槽、发起 Copy Request 并在新固件稳定运行后完成确认。Python 上位机提供串口与 TCP 双通道升级入口，支持 BIN 文件选择、分包发送、ACK 校验、进度显示与 TCP 自动重连，适合展示完整的嵌入式系统协同能力。

## ✨ 核心功能特性

- **Bootloader 完整跳转逻辑**：`boot_upgrade.c` 实现 `PREPARE_REQUEST -> SLOT_READY -> COPY_REQUEST -> DONE -> IDLE` 状态流转，支持 A/B 槽位切换、运行区镜像复制、向量表合法性检查、VTOR/MSP 切换与异常停留指示。
- **A/B 双备份 + 防 brick**：`boot_param` 在 `0x08010000` 保存魔术字、结构版本、当前槽、待验证槽、固件大小、CRC32、确认标志与错误码；新 App 未确认时累计 `boot_try_count`，超过 `BOOT_MAX_TRY_COUNT=3` 自动从最后确认槽回滚。
- **FreeRTOS 多任务框架**：`main.c` 创建 `defaultTask`、`CanFlashTask`、`TcpIapTask` 与独立 `IAP_Task`，使用 UART/SPI Flash Mutex、lwIP Ready Semaphore 和 `IAP_slot` 静默模式，避免升级协议与调试输出、CAN/SPI 任务抢占资源。
- **IAP 协议完整实现**：`iap_protocol.c` 支持帧头接收、长度校验、CRC16-Modbus、ACK/错误码、`QUERY_INFO`、`START_UPGRADE`、`SEND_DATA`、`END_UPGRADE`、`QUERY_STATUS`、`RESET_DEVICE` 等命令处理。
- **Python GUI 上位机**：`host/Serial_Port_Assistant.py` 基于 Tkinter，封装 `SerialTransport` 与 `TcpTransport`，支持 UART + TCP 双通道、协议帧解析、升级状态机、进度条、日志窗口、TCP 断线重连与设备重启后的二次握手。
- **外设支撑模块**：W25Q 系列 SPI Flash 读写/擦除/忙等待，CAN2 扩展帧收发与 3 路 ADC 电压数据回环验证，安全 UART 打印与互斥发送。

## 🧭 系统架构

```text
Python GUI
  ├─ UART 115200
  └─ TCP 192.168.0.115:5001
        ↓
FreeRTOS App
  ├─ IAP_Task: 解析协议、写入 A/B 槽
  ├─ TcpIapTask: lwIP netconn TCP Server
  ├─ CanFlashTask: ADC + CAN + SPI Flash 示例业务
  └─ App_ConfirmUpgradeIfNeeded(): 新固件自确认
        ↓ reset
Bootloader
  ├─ Prepare: 擦除 inactive slot
  ├─ Copy: pending slot -> APP_RUN_ADDR
  ├─ Verify: Vector + CRC32
  └─ Rollback: 未确认则恢复 current_slot
```

## 📁 目录结构

```text
firmware/
  BootLaoder/
    Core/Src/main.c              # Boot 入口，初始化 UART 后进入 Boot_Process
    MDK-ARM/boot_upgrade.c       # 启动决策、槽位擦除、复制、回滚、跳转
    MDK-ARM/boot_param.*         # Boot 参数块与 CRC32
    MDK-ARM/iap_def.h            # 状态机、槽位、Flash 地址规划
  APP/
    Core/Src/main.c              # FreeRTOS 任务、lwIP、CAN/SPI/UART 初始化
    MDK-ARM/iap_protocol.*       # 自定义 IAP 协议与 CRC16
    MDK-ARM/iap_task.*           # 升级会话状态、分包写入、结束校验
    MDK-ARM/iap_storage.*        # A/B 槽 Flash 写入
    MDK-ARM/app_confirm.*        # 新 App 启动后升级确认
    MDK-ARM/tcpserver.*          # lwIP TCP IAP Server
    MDK-ARM/Custom_*.c           # UART / SPI Flash / CAN 驱动封装
host/
  Serial_Port_Assistant.py       # UART + TCP Python GUI 上位机
```

## ⚡ 快速开始

1. 使用 Keil MDK-ARM 分别打开 `firmware/BootLaoder/MDK-ARM/Boot.uvprojx` 与 `firmware/APP/MDK-ARM/FreeRTOS.uvprojx`。
2. 先烧录 Bootloader，再按链接脚本地址编译 App。当前地址规划：`PARAM_ADDR=0x08010000`，`APP_RUN_ADDR=0x08020000`，`APP_A_ADDR=0x08060000`，`APP_B_ADDR=0x080A0000`，单槽大小 `256KB`。
3. 运行上位机：

```bash
pip install pyserial
python host/Serial_Port_Assistant.py
```

4. UART 默认 `115200 8N1`；TCP 默认监听端口 `5001`，工程静态 IP 为 `192.168.0.115`。选择 BIN 文件后点击升级，上位机会先触发 Boot 擦除备用槽，设备重启后再次握手并开始分包写入。

## 📦 协议格式

所有多字节字段均为小端序，帧总长为 `10 + PayloadLen`：

```text
+---------+----------+-------------+------------+----------+
| CMD 2B  | LEN 2B   | Payload NB  | Reserve 4B | CRC16 2B |
+---------+----------+-------------+------------+----------+
```

`Reserve` 固定填 `0x00000000`，`CRC16` 使用 Modbus 多项式 `0xA001`，覆盖 `CMD + LEN + Payload + Reserve`。`START_UPGRADE` 负载为 `version + size + crc32`，`SEND_DATA` 负载为 `offset + chunk`，固件最终使用 CRC32 做整包完整性校验。

## 🏆 项目亮点

- 将 Boot 与 App 解耦：Boot 只信任已确认槽，App 只负责接收与确认，职责边界清晰。
- 升级失败可恢复：掉电、CRC 错误、新 App 未确认等场景不会直接覆盖最后稳定版本。
- UART/TCP 共用协议处理入口：`iap_link_t` 抽象发送通道，后续可扩展 WiFi、4G 或其他链路。
- 具备工程化细节：Flash 写后校验、参数块 CRC、互斥量保护、协议静默模式、TCP 流式重同步与自动重连。

## ⚠️ 注意事项

本仓库聚焦 IAP/OTA 核心链路，主工程入口建议使用 `firmware/` 与 `host/`；根目录中文备份文件夹仅作历史归档参考。实际移植时需要根据芯片容量、Boot/App 链接地址、以太网 PHY 与板级引脚重新校准 Flash 分区和工程配置。

## 📄 License

MIT License

## ⭐ Star & Contact

如果这个项目对你理解 STM32 Bootloader、FreeRTOS 多任务升级或嵌入式远程维护有帮助，欢迎 Star 支持。交流建议、移植问题或实习/项目沟通，可通过 GitHub Issues 联系。
