#ifndef __ISOTP_H
#define __ISOTP_H

#include "can_if.h"
#include <stdint.h>

/* 收到完整一帧应用层 PDU 时的回调（在调用 isotp_rx_frame 的任务上下文执行） */
typedef void (*isotp_rx_cb_t)(const uint8_t *pdu, uint16_t len);

void isotp_init(void);
void isotp_set_rx_callback(isotp_rx_cb_t cb);

/* 把一帧原始 CAN 丢进来，内部按 ISO 15765-2 重组
 * 只处理 UDS_REQ_ID 方向；流控帧在这里被识别并交给发送状态机 */
void isotp_rx_frame(const can_frame_t *f);

/* 发起一次发送。len<=7 走单帧直接发完；len>7 发首帧并在 isotp_tick 里继续
 * 返回 1 = 已发起，0 = 参数错误或上一帧还没发完 */
uint8_t isotp_send_start(const uint8_t *pdu, uint16_t len);

/* 必须被通信任务周期性调用（建议 <=1ms 间隔），负责连续帧节奏、等流控、超时判定 */
void isotp_tick(void);

/* 1 = 正在发送（含等流控） */
uint8_t isotp_tx_busy(void);

#endif /* __ISOTP_H */
