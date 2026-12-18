#ifndef __CAN_IF_H
#define __CAN_IF_H

#include "stm32f1xx_hal.h"
#include "FreeRTOS.h"
#include "queue.h"

/* hcan 由 CubeMX 生成的 can.c 定义，这里只引用 */
extern CAN_HandleTypeDef hcan;

#define CANIF_QUEUE_LEN   16u

typedef struct
{
    uint32_t id;
    uint8_t  dlc;
    uint8_t  data[8];
} can_frame_t;

/* 初始化：配置接收过滤器、开 FIFO0 中断、启动 CAN */
void can_if_init(void);

/* 发送一帧（标准帧，数据帧）。返回 1 成功，0 失败（邮箱忙或错误） */
uint8_t can_if_send(uint32_t id, const uint8_t *data, uint8_t dlc);

/* 从接收队列取一帧；超时返回 0 表示没取到 */
uint8_t can_if_recv(can_frame_t *frame, uint32_t timeout_ms);

/* 统计：总线错误计数，用于诊断自检 */
uint32_t can_if_error_count(void);

#endif /* __CAN_IF_H */
