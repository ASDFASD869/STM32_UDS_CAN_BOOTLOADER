#include "uds_did.h"
#include "uds_cfg.h"
#include "can_if.h"
#include "stm32f1xx_hal.h"
#include <string.h>

/* ------------------------- 静态数据区 ------------------------- */
/* 这些内容应当来自产品定义；换成你自己的真实信息即可 */
static uint8_t       s_vin[18]      = "LZTEST10300012345";     /* 17 位 VIN，可写 */
static const uint8_t s_part_no[12]  = "SF61-CTRL-01";
static const uint8_t s_sw_no[11]    = "APP-V1.0.0 ";
static const uint8_t s_hw_no[4]     = "HW1 ";
static const uint8_t s_supplier[4]  = "DBAO";                  /* 供应商代号 */

/* VIN 读写：因为要支持 0x2E 写入，必须用 RAM 变量而不是 const 数组 */
static uint16_t read_vin(uint8_t *out, uint16_t max_len)
{
    if (max_len < 17u) { return 0u; }
    memcpy(out, s_vin, 17u);
    return 17u;
}

static uint8_t write_vin(const uint8_t *in, uint16_t len)
{
    if (len != 17u) { return 0u; }
    memcpy(s_vin, in, 17u);
    return 1u;
}

/* ------------------------- 可写参数（RAM 模拟 EEPROM）------------------------- */
typedef struct
{
    uint8_t  can_baud_idx;   /* 0=125k 1=250k 2=500k 3=1000k */
    uint8_t  node_id;
    uint16_t reserved;
} ecu_param_t;

static ecu_param_t s_param = { 2u, 0x7E0u & 0xFFu, 0u };

static uint8_t  s_session = UDS_SESSION_DEFAULT;
static uint32_t s_boot_tick = 0;

/* ------------------------- 动态读回调 ------------------------- */
/* 0xF010 CAN 参数：2 字节 */
static uint16_t read_can_param(uint8_t *out, uint16_t max_len)
{
    if (max_len < 2u) { return 0u; }
    out[0] = s_param.can_baud_idx;
    out[1] = s_param.node_id;
    return 2u;
}

static uint8_t write_can_param(const uint8_t *in, uint16_t len)
{
    if (len != 2u) { return 0u; }
    if (in[0] > 3u) { return 0u; }
    s_param.can_baud_idx = in[0];
    s_param.node_id      = in[1];
    return 1u;
}

/* 0xF011 设备运行时长：4 字节，单位秒（只读） */
static uint16_t read_uptime(uint8_t *out, uint16_t max_len)
{
    uint32_t ms, sec;
    if (max_len < 4u) { return 0u; }
    ms  = HAL_GetTick() - s_boot_tick;
    sec = ms / 1000u;
    out[0] = (uint8_t)(sec >> 24);
    out[1] = (uint8_t)(sec >> 16);
    out[2] = (uint8_t)(sec >> 8);
    out[3] = (uint8_t)(sec);
    return 4u;
}

/* 0xF012 CAN 错误计数：2 字节（只读） */
static uint16_t read_can_err(uint8_t *out, uint16_t max_len)
{
    uint32_t c;
    if (max_len < 2u) { return 0u; }
    c = can_if_error_count();
    if (c > 0xFFFFu) { c = 0xFFFFu; }
    out[0] = (uint8_t)(c >> 8);
    out[1] = (uint8_t)(c & 0xFFu);
    return 2u;
}

/* ------------------------- DID 表 ------------------------- */
static const uds_did_item_t s_did_table[] =
{
    /* DID      可读 可写 长度 静态数据       动态读        动态写 */
    { 0xF190u, 1u, 1u, 17u, NULL,            read_vin,      write_vin },  /* VIN，可写 */
    { 0xF187u, 1u, 0u, 12u, s_part_no,       NULL,          NULL },   /* 零件号 */
    { 0xF188u, 1u, 0u, 11u, s_sw_no,          NULL,          NULL },   /* 软件版本 */
    { 0xF189u, 1u, 0u, 4u,  s_hw_no,          NULL,          NULL },   /* 硬件版本 */
    { 0xF18Au, 1u, 0u, 4u,  s_supplier,       NULL,          NULL },   /* 供应商 */
    { 0xF010u, 1u, 1u, 2u,  NULL,             read_can_param, write_can_param },
    { 0xF011u, 1u, 0u, 4u,  NULL,             read_uptime,   NULL },
    { 0xF012u, 1u, 0u, 2u,  NULL,             read_can_err,  NULL },
};

#define DID_TABLE_LEN  (sizeof(s_did_table) / sizeof(s_did_table[0]))

void uds_did_init(void)
{
    s_boot_tick = HAL_GetTick();
}

const uds_did_item_t *uds_did_find(uint16_t did)
{
    uint32_t i;
    for (i = 0u; i < DID_TABLE_LEN; i++)
    {
        if (s_did_table[i].did == did)
        {
            return &s_did_table[i];
        }
    }
    return NULL;
}

uint8_t uds_did_get_session(void)
{
    return s_session;
}

void uds_did_set_session(uint8_t session)
{
    s_session = session;
}
