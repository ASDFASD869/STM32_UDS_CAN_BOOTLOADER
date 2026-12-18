# STM32 UDS over CAN 诊断节点 + CAN Bootloader

基于 STM32F103ZET6 + FreeRTOS 的车载诊断节点，实现 ISO 14229（UDS）诊断服务与 ISO 15765-2（ISO-TP）传输层，并配套一个可通过 CAN 总线远程升级固件的 Bootloader。

> 目标场景：汽车 ECU 诊断与 OTA 刷写。整条链路（上位机 → CAN → ISO-TP → UDS → Flash 操作）全部手写，不依赖第三方协议库。

---

## 1. 功能清单

### 1.1 诊断服务（UDS / ISO 14229-1）

| SID | 服务 | 说明 |
|-----|------|------|
| 0x10 | DiagnosticSessionControl | 默认/编程/扩展三种会话，会话切换有超时回退 |
| 0x11 | ECUReset | 硬复位，复位前回肯定响应 |
| 0x22 | ReadDataByIdentifier | 按 DID 读数据，支持多 DID |
| 0x27 | SecurityAccess | 安全访问，seed/key 分两级，错误 3 次锁定 10s |
| 0x2E | WriteDataByIdentifier | 按 DID 写数据（VIN、CAN 参数） |
| 0x31 | RoutineControl | 0xFF00 擦除内存、0xFF01 CRC32 校验 |
| 0x34 | RequestDownload | 请求下载，返回 maxNumberOfBlockLength |
| 0x36 | TransferData | 分块传输，块序号校验与回绕 |
| 0x37 | RequestTransferExit | 传输结束 |
| 0x3E | TesterPresent | 保持会话，维持 S3 计时 |

### 1.2 传输层（ISO-TP / ISO 15765-2）

- 单帧（SF）、首帧（FF）、连续帧（CF）、流控帧（FC）完整实现
- 多帧发送用 STmin 流控节流，接收侧带序号校验与 N_Cr 超时
- 双缓冲，PDU 上限 128 字节，ISO-TP 缓冲 256 字节

### 1.3 Bootloader

- Boot / Param / AppA（预留 AppB）四分区
- 上电校验 App 区栈顶指针与 CRC，失败则停留 Boot 等待刷写
- 刷写失败或掉电可回滚到旧固件（单槽 + 标志位方案）
- 上位机 Python 脚本完成擦除 → 下载 → 校验 → 复位全流程

---

## 2. 系统架构

```
 ┌──────────────┐   CAN 500kbps   ┌─────────────────────────────────────┐
 │  PC 上位机    │◄───────────────►│  STM32F103ZET6                      │
 │ uds_client.py│  0x7E0 / 0x7E8  │                                     │
 └──────────────┘                 │  can_if ── isotp ── uds_server      │
                                  │                       │             │
                                  │                    flash_if         │
                                  │                       │             │
                                  │              ┌────────┴────────┐    │
                                  │              │ 内部 Flash 分区  │    │
                                  │              └─────────────────┘    │
                                  └─────────────────────────────────────┘
```

### 2.1 Flash 分区表（ZET6，页大小 2KB）

| 分区 | 起始地址 | 大小 | 用途 |
|------|----------|------|------|
| Boot | 0x08000000 | 32 KB | Bootloader + 完整 UDS 协议栈 |
| Param | 0x08008000 | 2 KB | 升级标志、固件长度、CRC |
| AppA | 0x08010000 | 128 KB | 应用固件 |
| AppB | 0x08030000 | 128 KB | 预留（双槽方案，当前未启用） |

---

## 3. 关键设计决策

这几条是踩过坑之后定下来的，面试时是重点：

1. **擦除与 CRC 必须先回 `7F xx 78`（responsePending）**
   擦 64KB ≈ 32 页 × 20ms ≈ 640ms，远超 P2 = 50ms。做法是在协议栈里放一个 pending 缓冲，由 `uds_server_tick()` 在任务循环里逐页擦除、逐块计算 CRC，非阻塞分片。

2. **`maxNumberOfBlockLength = 254`**
   该值**包含** SID 与块序号两字节，所以每块数据是 252 字节，响应 `74 20 00 FE`。网上大量教程写 `00 FA`（250）是给 248 字节数据用的，照抄会导致 PC 端与 MCU 端对齐错位。

3. **CRC 用软件实现，不用 F103 硬件 CRC**
   F103 的 CRC 外设多项式固定为 0x04C11DB7、只接受 32 位字，与 PC 端 `zlib.crc32`（反射多项式 0xEDB88320、按字节）口径不一致。软件实现保证两端可交叉验证。

4. **ALFID 按位拆分**
   高半字节 = 地址字段字节数，低半字节 = 长度字段字节数。`0x44` 表示地址 4 字节 + 长度 4 字节；`dataFormatIdentifier` 填 `0x00`（不压缩不加密）。

5. **F103 Flash 写入约束**
   只能半字（16 位）编程；`HAL_FLASH_Program()` 第三形参类型是 `uint64_t` 但只取低 16 位；写入前目标页必须是 0xFF 状态；擦除标志清零由 `HAL_FLASHEx_Erase()` 内部完成，旧宏 `FLASH_FLAG_WRPRTERR` 在新版 HAL 中已不存在。

6. **跳过 Bootloader 跳转的三个必做动作**
   校验栈顶 `(sp & 0x2FFE0000) == 0x20000000`、设置 `SCB->VTOR = app_addr`、`__set_MSP(sp)`，并在跳转前关中断、`HAL_DeInit()`、清 SysTick。

---

## 4. 实测指标

> 数据来自 ZET6 实板 + USB-CAN 分析仪，500kbps。

| 指标 | 数值 |
|------|------|
| 固件大小 | xx KB |
| 整片擦除（32KB） | xx ms |
| 64KB 完整刷写耗时 | xx s |
| 平均块间隔 | xx ms |
| 传输丢帧 / 重传次数 | 0 / 0 |
| CRC 校验（64KB） | xx ms |
| 掉电回滚验证 | 通过（中断后回旧固件） |

---

## 5. 硬件

| 器件 | 型号 | 说明 |
|------|------|------|
| 主控 | STM32F103ZET6（霸道 V2） | 512KB Flash / 64KB SRAM |
| CAN 收发器 | TJA1050 模块 | TX/RX 接 PA12/PA11 |
| CAN 分析仪 | USB-CAN | 上位机侧 |
| 调试器 | ST-Link V2 | 烧录与在线调试 |

接线：`PA11 = CAN_RX`、`PA12 = CAN_TX`，总线两端各接 120Ω 终端电阻。

---

## 6. 目录结构

```
.
├── Core/                 # CubeMX 生成（HAL 初始化、时钟、FreeRTOS）
├── app/
│   └── uds_app.c/h       # UDS 任务入口，协议栈与 RTOS 的粘合层
├── bsp/
│   ├── can_if.c/h        # CAN 底层收发、过滤器配置
│   └── flash_if.c/h      # 擦除/写入/读回/CRC32
├── protocol/
│   ├── uds_cfg.h         # 全部可配参数（ID、定时、缓冲大小）
│   ├── isotp.c/h         # ISO 15765-2 传输层
│   ├── uds_did.c/h       # DID 数据表
│   └── uds_server.c/h    # UDS 服务分发与状态机
├── tools/
│   └── uds_client.py     # PC 端上位机（诊断 + 刷写）
├── docs/                 # 协议表、测试步骤、抓包记录
└── README.md
```

---

## 7. 编译与烧录

**环境**：Keil MDK 5.x + STM32CubeMX 6.x + ARM Compiler 5/6

1. 用 STM32CubeMX 打开 `*.ioc`，确认 CAN1 已启用、FreeRTOS 已启用（CMSIS_V2，heap_4，TOTAL_HEAP_SIZE 24576，TICK 1000Hz）
2. Keil 打开 `MDK-ARM/*.uvprojx`，编译
3. **烧录顺序：先烧 App 工程，再烧 Boot 工程**（否则 Boot 会把 App 区当空区）
4. Keil 的 Flash Download 设置里必须选 `Erase Sectors`，不能选 `Erase Full Chip`

**App 工程额外配置**（跳转能成功的前提）：

- Target → IROM1 起始 `0x08010000`，大小 `0x20000`
- `main()` 第一行（`HAL_Init()` 之前）加 `SCB->VTOR = 0x08010000;`
- User 选项卡 → After Build 加 `fromelf --bin --output Objects\app.bin Objects\*.axf`

---

## 8. 上位机使用

```bash
pip install -r tools/requirements.txt

# 诊断示例
python tools/uds_client.py --channel can0 session extended
python tools/uds_client.py --channel can0 read 0xF190
python tools/uds_client.py --channel can0 security

# 刷写
python tools/uds_client.py --channel can0 flash Objects/app.bin
```

> 若使用的是厂商私有 DLL 的 USB-CAN（不支持 python-can 的 slcan/pcan），则改用厂商 GUI 按 `docs/测试步骤.md` 里的报文表手工发包。

---

## 9. 开发时间线

| 时间 | 内容 |
|------|------|
| 2026.11.19 – 11.24 | CAN 驱动 + Loopback / Normal 模式自测 |
| 2026.11.25 – 12.02 | ISO-TP 传输层，单帧/多帧收发打通 |
| 2026.12.03 – 12.09 | UDS 服务层：0x10/0x22/0x27/0x2E/0x3E + NRC |
| 2026.12.10 – 12.17 | Bootloader 工程分离，flash_if，0x31 擦除 + 0x34 下载 |
| 2026.12.18 – 12.20 | 0x36/0x37/CRC 校验、上位机刷写、掉电回滚验证 |

---

## 10. 已知问题 / TODO

- [ ] 协议层目前直接 `#include "flash_if.h"`，耦合过紧；计划改为函数指针注册，便于主机侧打桩做回归测试
- [ ] AppB 双槽切换未启用，掉电回滚走的是单槽 + 标志位方案
- [ ] NRC 目前覆盖 4 类核心错误码（0x13 / 0x24 / 0x31 / 0x33），完整 7 类待补
- [ ] 未做 CAN 总线错误帧统计与 Bus-Off 恢复测试

---

## 11. License

MIT
