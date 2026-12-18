#ifndef __UDS_CFG_H
#define __UDS_CFG_H

/* ============================================================================
 * S1 · UDS on CAN 工程公共配置
 * 改这里就能切物理寻址 ID、缓冲区大小、超时参数
 * ==========================================================================*/

/* ---- CAN 物理寻址 ID（标准帧）---- */
#define UDS_REQ_ID              0x7E0u    /* Tester -> ECU，ECU 监听此 ID */
#define UDS_RESP_ID             0x7E8u    /* ECU -> Tester，ECU 用此 ID 回复 */

/* ---- 缓冲区 ---- */
#define UDS_PDU_MAX             128u      /* 应用层单条 UDS 报文最大字节数 */
#define UDS_ISOTP_BUF_MAX       256u      /* ISO-TP 重组缓冲，做刷写时需 >= 块大小 */

/* ---- 定时参数（毫秒）---- */
#define UDS_P2_MS               50u       /* 收到请求到开始响应的最长等待 */
#define UDS_P2STAR_MS           5000u     /* 收到 NRC 0x78 后允许的延长等待 */
#define UDS_S3_MS                  5000u     /* 非默认会话无请求后回落默认会话 */
#define ISOTP_N_BS_MS           1000u     /* 等流控帧超时 */
#define ISOTP_N_CR_MS           1000u     /* 等连续帧超时 */

/* ---- 安全访问 ---- */
#define UDS_SEED_LEN            4u        /* seed 字节数 */
#define UDS_MAX_KEY_ATTEMPTS    3u        /* 连续错 key 次数上限 */
#define UDS_DELAY_AFTER_FAIL_MS 10000u    /* 超限后的锁定时间 */

/* ---- 会话类型编码（ISO 14229-1）---- */
#define UDS_SESSION_DEFAULT     0x01u
#define UDS_SESSION_PROGRAMMING 0x02u
#define UDS_SESSION_EXTENDED    0x03u

/* ---- 常用负响应码 ---- */
#define NRC_GENERAL_REJECT              0x10u
#define NRC_SERVICE_NOT_SUPPORTED       0x11u
#define NRC_SUBFUNC_NOT_SUPPORTED       0x12u
#define NRC_INCORRECT_LEN               0x13u
#define NRC_CONDITIONS_NOT_CORRECT      0x22u
#define NRC_REQUEST_SEQUENCE_ERROR      0x24u
#define NRC_REQUEST_OUT_OF_RANGE        0x31u
#define NRC_SECURITY_ACCESS_DENIED      0x33u
#define NRC_INVALID_KEY                 0x35u
#define NRC_EXCEED_ATTEMPTS             0x36u
#define NRC_DELAY_NOT_EXPIRED           0x37u
#define NRC_RESPONSE_PENDING            0x78u
#define NRC_SUBFUNC_NOT_SUPPORTED_SESS  0x7Eu
#define NRC_SERVICE_NOT_SUPPORTED_SESS  0x7Fu
#define NRC_GENERAL_PROGRAMMING_FAILURE 0x72u

/* 刷写相关 */
#define UDS_RID_ERASE_MEM     0xFF00u
#define UDS_RID_CHECK_CRC     0xFF01u
#define UDS_DL_MAX_BLOCK_LEN  254u    /* 0x36 整条 PDU 上限 = 252 数据 + SID + 块号 */
#define UDS_CRC_CHUNK    1024u /* 每 tick 算多少字节 CRC，64KB 约 64 个 tick 完成 */

#endif /* __UDS_CFG_H */
