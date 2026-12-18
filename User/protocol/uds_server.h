#ifndef __UDS_SERVER_H
#define __UDS_SERVER_H

#include <stdint.h>

void uds_server_init(void);

/* 处理一条完整 UDS 请求 PDU，把响应写进 resp
 * 返回响应长度；返回 0 表示本请求不需要响应（如抑制肯定响应） */
uint16_t uds_server_process(const uint8_t *req, uint16_t req_len, uint8_t *resp);

/* 周期调用：处理 S3 会话超时、ECU 复位延时 */
void uds_server_tick(void);
/* 当前会话 / 当前安全等级，供上层查询 */
uint8_t uds_server_session(void);
uint8_t uds_server_security(void);
/* 取出 0x31 擦除完成等"迟到"的响应，返回 1 表示取到 */
uint8_t uds_server_poll(uint8_t *resp,uint16_t *len);
#endif /* __UDS_SERVER_H */
