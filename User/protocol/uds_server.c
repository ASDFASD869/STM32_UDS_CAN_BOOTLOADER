#include "uds_server.h"
#include "uds_cfg.h"
#include "uds_did.h"
#include "isotp.h"
#include "stm32f1xx_hal.h"
#include "flash_if.h"
#include <string.h>

/* ============================================================================
 * UDS 服务端（ISO 14229-1 子集）
 *   0x10 会话控制        0x11 ECU 复位
 *   0x27 安全访问        0x22 按 DID 读
 *   0x2E 按 DID 写       0x31 例程控制
 *   0x3E TesterPresent
 * ==========================================================================*/

static uint8_t  s_session      = UDS_SESSION_DEFAULT;
static uint8_t  s_security     = 0u;    /* 0 未解锁 / 1 一级 / 2 二级 */
static uint32_t s_s3_tick      = 0;
static uint32_t s_seed         = 0;
static uint8_t  s_seed_valid   = 0;
static uint8_t  s_key_attempts = 0;
static uint32_t s_lock_until   = 0;
static uint8_t  s_reset_pending = 0;
static uint32_t s_reset_at     = 0;
/* ---- 0x31 擦除：分片进行，先回 78 ---- */
static uint8_t s_erase_busy  =0;
static uint32_t s_erase_next =0;/* 下一个要擦的页首地址 */
static uint32_t s_erase_end =0;
static uint8_t s_erase_err  =0;
/* ---- 0x34 / 0x36 下载上下文 ---- */
static uint8_t s_dl_active =0;
static uint32_t s_dl_addr= 0;
static uint32_t s_dl_size =0;
static uint32_t  s_dl_written =0;
/* ---- 待发送的异步响应 ---- */
static uint8_t s_pend_vaild =0;
static uint8_t s_pend_buf[16];
static uint16_t s_pend_len =0;
/* ---- 0x36 块序号期望值 ---- */
static uint8_t  s_dl_exp_bsc = 1u;
/* ---- 0x31 FF01 CRC 分片计算 ---- */
static uint8_t s_crc_busy =0u;
static uint32_t s_crc_pos=0u;
static uint32_t s_crc_remain =0u;
static uint32_t s_crc_val =0xFFFFFFFFu;
/* ------------------------- 工具 ------------------------- */
static uint16_t nrc(uint8_t *resp, uint8_t sid, uint8_t code)
{
    resp[0] = 0x7Fu;
    resp[1] = sid;
    resp[2] = code;
    return 3u;
}

/* 安全访问的密钥算法，PC 端脚本必须与此完全一致
 * 面试可讲：这里用可逆异或+移位，属于"混淆"级别；量产应换成 AES-CMAC + 每 ECU 独立密钥 */
static uint32_t uds_calc_key(uint32_t seed)
{
    uint32_t k = seed ^ 0x5A5A5A5Au;
    k = (uint32_t)((k << 3) | (k >> 29));      /* 循环左移 3 位 */
    k += 0x12345678u;
    return k;
}

static void enter_session(uint8_t session)
{
    s_session     = session;
    s_security    = 0u;
    s_seed_valid  = 0u;
    s_s3_tick     = HAL_GetTick();
    uds_did_set_session(session);
}

/* ------------------------- 0x10 会话控制 ------------------------- */
static uint16_t svc_session_control(const uint8_t *req, uint16_t req_len, uint8_t *resp)
{
    uint8_t sub;
    uint8_t sup;

    if (req_len < 2u)
    {
        return nrc(resp, 0x10u, NRC_INCORRECT_LEN);
    }

    sub = (uint8_t)(req[1] & 0x7Fu);
    sup = (uint8_t)((req[1] & 0x80u) != 0u);

    if ((sub != UDS_SESSION_DEFAULT) && (sub != UDS_SESSION_PROGRAMMING) && (sub != UDS_SESSION_EXTENDED))
    {
        return nrc(resp, 0x10u, NRC_SUBFUNC_NOT_SUPPORTED);
    }

    enter_session(sub);

    if (sup)
    {
        return 0u;    /* 抑制肯定响应 */
    }

    resp[0] = 0x50u;
    resp[1] = sub;
    /* P2max：10ms 为单位，50ms -> 5；P2*max：10ms 为单位，5000ms -> 500 */
    resp[2] = (uint8_t)((UDS_P2_MS / 10u) >> 8);
    resp[3] = (uint8_t)((UDS_P2_MS / 10u) & 0xFFu);
    resp[4] = (uint8_t)((UDS_P2STAR_MS / 10u) >> 8);
    resp[5] = (uint8_t)((UDS_P2STAR_MS / 10u) & 0xFFu);
    return 6u;
}

/* ------------------------- 0x27 安全访问 ------------------------- */
static uint16_t svc_security_access(const uint8_t *req, uint16_t req_len, uint8_t *resp)
{
    uint8_t  sub;
    uint8_t  level;
    uint32_t key;
    uint32_t now = HAL_GetTick();
    uint32_t i;

    if (req_len < 2u)
    {
        return nrc(resp, 0x27u, NRC_INCORRECT_LEN);
    }

    sub = req[1];

    if ((sub == 0u) || (sub > 0x04u))
    {
        return nrc(resp, 0x27u, NRC_SUBFUNC_NOT_SUPPORTED);
    }

    level = (uint8_t)((sub + 1u) / 2u);    /* 0x01/0x02 -> 1 级，0x03/0x04 -> 2 级 */

    /* 锁定期间拒绝任何安全访问（防止暴力破解） */
    if ((s_lock_until != 0u) && ((int32_t)(now - s_lock_until) < 0))
    {
        return nrc(resp, 0x27u, NRC_DELAY_NOT_EXPIRED);
    }
    s_lock_until = 0u;

    /* ---- 请求种子（奇数子功能）---- */
    if ((sub & 0x01u) != 0u)
    {
        /* 二级安全访问只在非默认会话下开放 */
        if ((level == 2u) && (s_session == UDS_SESSION_DEFAULT))
        {
            return nrc(resp, 0x27u, NRC_CONDITIONS_NOT_CORRECT);
        }

        /* 已解锁则回全 0 种子 */
        if (s_security >= level)
        {
            memset(&resp[2], 0, UDS_SEED_LEN);
            resp[0] = 0x67u;
            resp[1] = sub;
            return (uint16_t)(2u + UDS_SEED_LEN);
        }

        /* 用 tick + 简单扰动生成种子，并保证不为 0 */
        s_seed  = (uint32_t)HAL_GetTick() * 1103515245u + 12345u;
        s_seed ^= (uint32_t)(HAL_GetTick() << 7);
        if (s_seed == 0u) { s_seed = 0x0000BEEFu; }

        s_seed_valid = 1u;
        resp[0] = 0x67u;
        resp[1] = sub;
        for (i = 0u; i < UDS_SEED_LEN; i++)
        {
            resp[2u + i] = (uint8_t)((s_seed >> (8u * (UDS_SEED_LEN - 1u - i))) & 0xFFu);
        }
        return (uint16_t)(2u + UDS_SEED_LEN);
    }

    /* ---- 发送密钥（偶数子功能）---- */
    if (!s_seed_valid)
    {
        return nrc(resp, 0x27u, NRC_REQUEST_SEQUENCE_ERROR);   /* 没要种子就直接送 key */
    }

    if (req_len < (uint16_t)(2u + UDS_SEED_LEN))
    {
        return nrc(resp, 0x27u, NRC_INCORRECT_LEN);
    }

    /* 大端拼接 + Python 端保持一致 */
    key = 0u;
    for (i = 0u; i < UDS_SEED_LEN; i++)
    {
        key = (uint32_t)((key << 8) | req[2u + i]);
    }

    if (key == uds_calc_key(s_seed))
    {
        s_security    = level;
        s_seed_valid  = 0u;
        s_key_attempts = 0u;

        resp[0] = 0x67u;
        resp[1] = sub;
        return 2u;
    }

    /* 密钥错误：累计次数，超限则锁定一段时间 */
    s_seed_valid = 0u;
    s_key_attempts++;
    if (s_key_attempts >= UDS_MAX_KEY_ATTEMPTS)
    {
        s_key_attempts = 0u;
        s_lock_until   = now + UDS_DELAY_AFTER_FAIL_MS;
        return nrc(resp, 0x27u, NRC_EXCEED_ATTEMPTS);
    }
    return nrc(resp, 0x27u, NRC_INVALID_KEY);
}

/* ------------------------- 0x22 读 DID ------------------------- */
static uint16_t svc_read_did(const uint8_t *req, uint16_t req_len, uint8_t *resp)
{
    uint16_t idx = 1u;
    uint16_t n;

    if ((req_len < 3u) || (((req_len - 1u) % 2u) != 0u))
    {
        return nrc(resp, 0x22u, NRC_INCORRECT_LEN);
    }

    resp[0] = 0x62u;

    for (n = 1u; n + 1u < req_len; n = (uint16_t)(n + 2u))
    {
        uint16_t did   = (uint16_t)((((uint16_t)req[n]) << 8) | req[n + 1u]);
        const uds_did_item_t *item;
        uint16_t got = 0u;

        /* 0xF186 活动会话由服务端直接回答 */
        if (did == 0xF186u)
        {
            resp[idx++] = (uint8_t)(did >> 8);
            resp[idx++] = (uint8_t)(did & 0xFFu);
            resp[idx++] = s_session;
            continue;
        }

        item = uds_did_find(did);
        if ((item == NULL) || (!item->readable))
        {
            return nrc(resp, 0x22u, NRC_REQUEST_OUT_OF_RANGE);
        }
        if ((uint16_t)(idx + 2u + item->size) > UDS_PDU_MAX)
        {
            return nrc(resp, 0x22u, NRC_GENERAL_REJECT);
        }

        resp[idx++] = (uint8_t)(did >> 8);
        resp[idx++] = (uint8_t)(did & 0xFFu);

        if (item->on_read != NULL)
        {
            got = item->on_read(&resp[idx], item->size);
        }
        else if (item->data != NULL)
        {
            memcpy(&resp[idx], item->data, item->size);
            got = item->size;
        }

        if (got == 0u)
        {
            return nrc(resp, 0x22u, NRC_REQUEST_OUT_OF_RANGE);
        }
        idx = (uint16_t)(idx + got);
    }
    return idx;
}

/* ------------------------- 0x2E 写 DID ------------------------- */
static uint16_t svc_write_did(const uint8_t *req, uint16_t req_len, uint8_t *resp)
{
    uint16_t did;
    uint16_t len;
    const uds_did_item_t *item;

    /* 约定：只有扩展会话且已通过安全访问才允许写 */
    if ((s_session != UDS_SESSION_EXTENDED) && (s_session != UDS_SESSION_PROGRAMMING))
    {
        return nrc(resp, 0x2Eu, NRC_SERVICE_NOT_SUPPORTED_SESS);
    }
    if (s_security == 0u)
    {
        return nrc(resp, 0x2Eu, NRC_SECURITY_ACCESS_DENIED);
    }

    if (req_len < 4u)
    {
        return nrc(resp, 0x2Eu, NRC_INCORRECT_LEN);
    }

    did = (uint16_t)((((uint16_t)req[1]) << 8) | req[2]);
    len = (uint16_t)(req_len - 3u);

    item = uds_did_find(did);
    if ((item == NULL) || (!item->writable))
    {
        return nrc(resp, 0x2Eu, NRC_REQUEST_OUT_OF_RANGE);
    }
    if (len != item->size)
    {
        return nrc(resp, 0x2Eu, NRC_INCORRECT_LEN);
    }

    if ((item->on_write == NULL))
    {
        return nrc(resp, 0x2Eu, NRC_REQUEST_OUT_OF_RANGE);   /* 只读 DID 或未实现写入 */
    }
    if (!item->on_write(&req[3], len))
    {
        return nrc(resp, 0x2Eu, NRC_REQUEST_OUT_OF_RANGE);
    }

    resp[0] = 0x6Eu;
    resp[1] = (uint8_t)(did >> 8);
    resp[2] = (uint8_t)(did & 0xFFu);
    return 3u;
}

/* ------------------------- 0x3E TesterPresent ------------------------- */
static uint16_t svc_tester_present(const uint8_t *req, uint16_t req_len, uint8_t *resp)
{
    if (req_len < 2u)
    {
        return nrc(resp, 0x3Eu, NRC_INCORRECT_LEN);
    }
    if ((req[1] & 0x7Fu) != 0u)
    {
        return nrc(resp, 0x3Eu, NRC_SUBFUNC_NOT_SUPPORTED);
    }

    s_s3_tick = HAL_GetTick();      /* 收到心跳，重置 S3 计时 */

    if ((req[1] & 0x80u) != 0u)
    {
        return 0u;
    }

    resp[0] = 0x7Eu;
    resp[1] = 0x00u;
    return 2u;
}

/* ------------------------- 0x11 ECU 复位 ------------------------- */
static uint16_t svc_ecu_reset(const uint8_t *req, uint16_t req_len, uint8_t *resp)
{
    uint8_t sub;

    if (req_len < 2u)
    {
        return nrc(resp, 0x11u, NRC_INCORRECT_LEN);
    }

    sub = (uint8_t)(req[1] & 0x7Fu);
    if ((sub < 0x01u) || (sub > 0x03u))
    {
        return nrc(resp, 0x11u, NRC_SUBFUNC_NOT_SUPPORTED);
    }

    /* 先把响应发出去，10ms 后再真正复位，否则响应来不及上总线 */
    s_reset_pending = 1u;
    s_reset_at      = HAL_GetTick() + 10u;

    if ((req[1] & 0x80u) != 0u)
    {
        return 0u;
    }

    resp[0] = 0x51u;
    resp[1] = sub;
    return 2u;
}

/* ------------------------- 0x31 例程控制 ------------------------- */
static uint16_t svc_routine_control(const uint8_t *req, uint16_t req_len, uint8_t *resp)
{
    uint8_t  sub;
    uint8_t  sup;
    uint16_t rid;   
    uint32_t addr;
    uint32_t size;
    
    if (req_len < 4u)
    {
        return nrc(resp, 0x31u, NRC_INCORRECT_LEN);
    }

    sub = (uint8_t)(req[1] & 0x7Fu);
    sup = (uint8_t)((req[1] & 0x80u) != 0u);

    if ((sub < 0x01u) || (sub > 0x03u))
    {
        return nrc(resp, 0x31u, NRC_SUBFUNC_NOT_SUPPORTED);
    }

    rid = (uint16_t)((((uint16_t)req[2]) << 8) | req[3]);

    switch (rid)
    {
        case UDS_RID_ERASE_MEM:  /* 31 01 FF 00 [addr4 size4] */
        {
            /* 擦除内存：S1 阶段先做接口，S2 阶段接 Flash 擦除 */
            /* 擦除会破坏程序，必须非默认会话 + 已解锁 */
            if(s_session == UDS_SESSION_DEFAULT)
            {
                return nrc(resp,0x31u,NRC_SERVICE_NOT_SUPPORTED_SESS);
            }
            if(s_security == 0U)
            {
                return nrc(resp,0x31u,NRC_SECURITY_ACCESS_DENIED);
            }
            if(sub != 0x01U)
            {
                return nrc(resp,0x31u,NRC_SUBFUNC_NOT_SUPPORTED);
            }
            if(s_erase_busy != 0U)
            {
                return nrc(resp,0x31u,NRC_CONDITIONS_NOT_CORRECT);
            }
            if(req_len ==4U)/* 简写：擦整个 AppA */
            {
                addr = FLASH_IF_APPA_ADDR;
                size = FLASH_IF_APPA_SIZE;
            }
            else if(req_len == 12U)/* 标准：addr + size */
            {
                addr = ((uint32_t)req[4]<<24)|((uint32_t)req[5]<<16)|((uint32_t)req[6]<<8)|(uint32_t)req[7];
                size  = ((uint32_t)req[8]<<24)|((uint32_t)req[9]<<16)|((uint32_t)req[10]<<8)|(uint32_t)req[11];
            }
            else
            {
                return nrc(resp,0x31u,NRC_INCORRECT_LEN);   
            }
            if(flash_if_addr_valid(addr,size)!=FLASH_IF_OK)
            {
                return nrc(resp,0x31u,NRC_REQUEST_OUT_OF_RANGE);
            }
            s_erase_next = addr&~(FLASH_IF_PAGE_SIZE-1U);/* 向下对齐页首 */
            s_erase_end =addr+size;
            s_erase_busy =1U;
            s_erase_err =0U;
            /* 关键：先回 responsePending，真正响应由 tick 擦完后给出 */
            return nrc(resp,0x31u,NRC_RESPONSE_PENDING);/* 先回 78 */
        }
        case UDS_RID_CHECK_CRC:   /* 检查刷写前置条件 */
        {
            if(sub!=0x01u)
            {
                return nrc(resp,0x31u,NRC_SUBFUNC_NOT_SUPPORTED);
            }
            if (s_session == UDS_SESSION_DEFAULT)
            {
                return nrc(resp, 0x31u, NRC_SERVICE_NOT_SUPPORTED_SESS);
            }
            if (s_security == 0u)
            {
                return nrc(resp, 0x31u, NRC_SECURITY_ACCESS_DENIED);
            }
            if(s_crc_busy!=0u)
            {
                return nrc(resp,0x31u,NRC_CONDITIONS_NOT_CORRECT);
            }
            if(req_len==4u)/* 简写：校验刚下载的那一段 */
            {
                addr =s_dl_addr;
                addr =s_dl_size;
            }
            else if(req_len ==12u)
            {
                addr=((uint32_t)req[4]<<24)|((uint32_t)req[5]<<16)|((uint32_t)req[6]<<8)|(uint32_t)req[7];
                size=((uint32_t)req[8]<<24)|((uint32_t)req[9]<<16)|((uint32_t)req[10]<<8)|(uint32_t)req[11];
            }
            else
            {
                return nrc(resp,0x31u,NRC_INCORRECT_LEN);
            }
            
            if((size==0u)||(flash_if_addr_valid(addr,size)!=FLASH_IF_OK))
            {
                return nrc(resp,0x31u,NRC_REQUEST_OUT_OF_RANGE);
            }
            s_crc_pos =addr;
            s_crc_remain =size;
            s_crc_val =0xFFFFFFFFu;
            s_crc_busy =1u;
            return nrc(resp,0x31u,NRC_RESPONSE_PENDING);/* 同样先回 78 */
        }
        case 0x0203u:   /* 检查刷写前置条件 */
        case 0x0201u:   /* 检查编程依赖 */
            break;
        default:
            return nrc(resp, 0x31u, NRC_REQUEST_OUT_OF_RANGE);
    }

    if (sup)
    {
        return 0u;
    }

    resp[0] = 0x71u;
    resp[1] = sub;
    resp[2] = (uint8_t)(rid >> 8);
    resp[3] = (uint8_t)(rid & 0xFFu);
    resp[4] = 0x00u;        /* routineStatusRecord：0=成功 */
    return 5u;
}

/* ------------------------- 0x34 请求下载 ------------------------- */
static uint16_t svc_request_download(const uint8_t *req,uint16_t req_len,uint8_t *resp)
{
    /* 0x34 请求下载：34 <DFI> <ALFID> <addr> <size> */
    uint8_t dfi;
    uint8_t alfid;
    uint8_t addr_len;
    uint8_t size_len;
    uint32_t addr =0U;
    uint32_t size =0U;
    uint32_t i;
    
    if(s_session==UDS_SESSION_DEFAULT)
    {
        return nrc(resp,0x34u,NRC_SERVICE_NOT_SUPPORTED_SESS);
    }
    if(s_security == 0U)
    {
        return nrc(resp,0x34u,NRC_SECURITY_ACCESS_DENIED);
    }
    if(req_len <3U)
    {
        return nrc(resp,0x34u,NRC_INCORRECT_LEN);
    }
    
    dfi  = req[1];
    alfid  = req[2];
    addr_len =(uint8_t)(alfid>>4);/* 高半字节 = 地址占几字节 */
    size_len = (uint8_t)(alfid & 0x0Fu);/* 低半字节 = 长度占几字节 */
    
    if((dfi!=0x00u)||(addr_len!=4u)||(size_len!=4u))
    {
        return nrc(resp,0x34u,NRC_REQUEST_OUT_OF_RANGE);
    }
    if(req_len !=(uint16_t)(3u+addr_len+size_len))
    {
        return nrc(resp,0x34u,NRC_INCORRECT_LEN);
    }
    for(i=0u;i<4u;i++)
    {
        addr = (addr<<8)|req[3u+i];
    }
    for(i=0u;i<4u;i++)
    {
        size = (addr<<8)|req[7u+i];
    }
    
    if((size ==0u)||(flash_if_addr_valid(addr,size)!=FLASH_IF_OK))
    {
        return nrc(resp,0x34u,NRC_REQUEST_OUT_OF_RANGE);
    }
    
    s_dl_active =1u;
    s_dl_addr=addr;
    s_dl_size=size;
    s_dl_written=0u;
    s_dl_exp_bsc=1u;/* 块号从 1 开始 */
    
    resp[0]=0x74u;
    resp[1]=0x20u;
    resp[2]=(uint8_t)(UDS_DL_MAX_BLOCK_LEN>>8);
    resp[3]=(uint8_t)(UDS_DL_MAX_BLOCK_LEN&0xFFu);/* 00 FE = 254 */
    return 4u;
}
/* ------------------------- 0x36 传输数据 ------------------------- */
static uint16_t svc_transfer_data(const uint8_t *req,uint16_t req_len,uint8_t *resp)
{
    /* 0x36 传输数据：36 <块号> <数据>
 * 每块数据长度 <= 252，块号从 01 起、FF 后回绕 00 */
    uint8_t bsc;
    uint16_t dlen;
    uint32_t addr;
    
    if(s_session ==UDS_SESSION_DEFAULT)
    {
        return nrc(resp,0x36u,NRC_SERVICE_NOT_SUPPORTED_SESS);
    }
    if(s_security==0u)
    {
        return nrc(resp, 0x36u, NRC_SECURITY_ACCESS_DENIED);
    }
    if(s_dl_active==0u)
    {
        return nrc(resp,0x36u,NRC_REQUEST_SEQUENCE_ERROR);/* 没发 0x34 */
    }
    if (req_len < 2u)
    {
        return nrc(resp, 0x36u, NRC_INCORRECT_LEN);
    }
    bsc=req[1];
    if(bsc!=s_dl_exp_bsc)
    {
        return nrc(resp,0x36u,NRC_REQUEST_SEQUENCE_ERROR);/* 块号乱序 */
    }
    dlen=(uint16_t)(req_len -2u);
    if(dlen==0u)
    {
        return nrc(resp, 0x36u, NRC_INCORRECT_LEN);
    }
    if((uint32_t)dlen>(s_dl_size - s_dl_written))
    {
        return nrc(resp, 0x36u, NRC_REQUEST_OUT_OF_RANGE);     /* 超出 0x34 申报长度 */
    }
    addr =s_dl_addr+s_dl_written;
    if(flash_if_write_buf(addr,&req[2],(uint32_t)dlen)!=FLASH_IF_OK)
    {
        return nrc(resp, 0x36u, NRC_GENERAL_PROGRAMMING_FAILURE);
    }
    s_dl_written = s_dl_written+(uint32_t)dlen;
    s_dl_exp_bsc =(uint8_t)(s_dl_exp_bsc+1u);/* FF -> 00 自然回绕 */
    #if UDS_APP_DEBUG
        printf("[0x36] bsc=%02X addr=0x%08X len=%u total=%u\r\n",(unsigned)bsc,(unsigned int)addr,(unsigned)dlen,(unsigned int)s_dl_written);
    #endif
    resp[0]=0x76u;
    resp[1]=bsc;  /* 原样回显块号 */
    return 2u;
}
/* ------------------------- 0x37 请求退出 ------------------------- */
static uint16_t svc_transfer_exit(const uint8_t *req, uint16_t req_len, uint8_t *resp)
{
    (void)req;
    (void)req_len;
    
    if (s_session == UDS_SESSION_DEFAULT)
    {
        return nrc(resp, 0x37u, NRC_SERVICE_NOT_SUPPORTED_SESS);
    }
    if (s_security == 0u)
    {
        return nrc(resp, 0x37u, NRC_SECURITY_ACCESS_DENIED);
    }
    if (s_dl_active == 0u)
    {
        return nrc(resp, 0x37u, NRC_REQUEST_SEQUENCE_ERROR);
    }
    if(s_dl_written<s_dl_size)
    {
        return nrc(resp,0x37u,NRC_REQUEST_SEQUENCE_ERROR);/* 数据没传完 */
    }
    
    s_dl_active=0u;
    
    resp[0]=0x77u;
    resp[1]=0x00u;/* transferResponseParameterRecord 长度 0 */
    return 2u;
}
/* ------------------------- 总入口 ------------------------- */
uint16_t uds_server_process(const uint8_t *req, uint16_t req_len, uint8_t *resp)
{
    if ((req == NULL) || (resp == NULL) || (req_len == 0u))
    {
        return 0u;
    }

    /* bit6 为保留位，必须为 0；bit7 在部分 SID（如 0x85）上合法，不做拦截 */
    if ((req[0] & 0x40u) != 0u)
    {
        return nrc(resp, req[0], NRC_INCORRECT_LEN);
    }

    switch (req[0])
    {
        case 0x10u: return svc_session_control(req, req_len, resp);
        case 0x11u: return svc_ecu_reset(req, req_len, resp);
        case 0x22u: return svc_read_did(req, req_len, resp);
        case 0x27u: return svc_security_access(req, req_len, resp);
        case 0x2Eu: return svc_write_did(req, req_len, resp);
        case 0x31u: return svc_routine_control(req, req_len, resp);
        case 0x34u: return svc_request_download(req,req_len,resp);
        case 0x36u: return svc_transfer_data(req,req_len,resp);
        case 0x37u: return svc_transfer_exit(req,req_len,resp);
        case 0x3Eu: return svc_tester_present (req, req_len, resp);             
        default:    return nrc(resp, req[0], NRC_SERVICE_NOT_SUPPORTED);
    }
}
void uds_server_tick(void)
{
    uint32_t now = HAL_GetTick();
    /* ---- 0x31 擦除：每 tick 擦一页，不让任务长时间阻塞 ---- */
    if(s_erase_busy!=0u)
    {
        if((s_erase_err==0u)&&(s_erase_next<s_erase_end))
        {
            if(flash_if_erase_page(s_erase_next)!=FLASH_IF_OK)
            {
                s_erase_err=2u;
            }
            s_erase_next+=FLASH_IF_PAGE_SIZE;
            return;/* 本 tick 只擦一页，下个 tick 接着来 */
        }
        s_erase_busy=0u;
        if(s_erase_err==0u)
        {
            s_pend_buf[0]=0x71u;
            s_pend_buf[1]=0x01u;
            s_pend_buf[2]=0xFFu;
            s_pend_buf[3]= 0x00u;
            s_pend_buf[4]= 0x00u;
            s_pend_len    = 5u;
        }
        else
        {
            s_pend_buf[0]=0x71u;
            s_pend_buf[1]=0x01u;
            s_pend_buf[3]=NRC_GENERAL_PROGRAMMING_FAILURE;
            s_pend_len    =3u;
        }
        s_pend_vaild=1u;
    }
    /* ---- 0x31 FF01 CRC：每 tick 算 1KB ---- */
    if(s_crc_busy!=0u)
    {
        if(s_crc_remain>0u)
        {
            uint32_t n=(s_crc_remain>UDS_CRC_CHUNK)?UDS_CRC_CHUNK:s_crc_remain;
            s_crc_val =flash_if_crc32_update(s_crc_val,(const uint8_t *)s_crc_pos,n);
            s_crc_pos +=n;
            s_crc_remain -=n;
            return;/* 本 tick 只算一块 */
        }
        s_crc_busy=0u;
        s_crc_val  = flash_if_crc32_final(s_crc_val);
        s_pend_buf[0]=0x71u;
        s_pend_buf[1]=0x01u;
        s_pend_buf[2]=0xFFu;
        s_pend_buf[3]=0x01u;
        s_pend_buf[4]=0x00u;/* routineStatusRecord：成功 */
        s_pend_buf[5]=(uint8_t)(s_crc_val>>24);
        s_pend_buf[6]=(uint8_t)(s_crc_val>>16);
        s_pend_buf[7]=(uint8_t)(s_crc_val>>8);
        s_pend_buf[8]=(uint8_t)(s_crc_val&0xFFu);
        s_pend_len=9u;
        s_pend_vaild=1u;
    }
    /* S3 会话超时：非默认会话长时间没有请求则回落，并重新上锁 */
    if (s_session != UDS_SESSION_DEFAULT)
    {
        if ((now - s_s3_tick) > UDS_S3_MS)
        {
            enter_session(UDS_SESSION_DEFAULT);
        }
    }
    /* ECU 复位延时执行 */
    if (s_reset_pending && ((int32_t)(now - s_reset_at) >= 0))
    {
        s_reset_pending = 0u;
        NVIC_SystemReset();
    }
}

uint8_t uds_server_poll(uint8_t *resp,uint16_t *len)
{
    if((s_pend_vaild==0u)||(resp==NULL)||(len==NULL))
    {
        return 0u;
    }
    memcpy(resp,s_pend_buf,s_pend_len);
    *len=s_pend_len;
    s_pend_vaild=0u;
    return 1u;
}
void uds_server_init(void)
{
    s_session       = UDS_SESSION_DEFAULT;
    s_security      = 0u;
    s_seed_valid    = 0u;
    s_key_attempts  = 0u;
    s_lock_until    = 0u;
    s_reset_pending = 0u;
    s_s3_tick       = HAL_GetTick();
    s_erase_busy=0u;
    s_erase_err=0u;
    s_erase_next=0u;
    s_erase_end=0u;
    s_dl_active=0u;
    s_dl_written=0u;
    s_pend_vaild=0u;
    s_pend_len=0u;
    s_dl_exp_bsc=1u;
    s_crc_busy=0u;
    s_crc_val=0xFFFFFFFFu;
    uds_did_set_session(UDS_SESSION_DEFAULT);
}

uint8_t uds_server_session(void)
{
    return s_session;
}

uint8_t uds_server_security(void)
{
    return s_security;
}
