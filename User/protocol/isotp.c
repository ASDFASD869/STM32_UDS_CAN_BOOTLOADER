#include "isotp.h"
#include "uds_cfg.h"
#include <string.h>

/* ------------------------- 接收侧 ------------------------- */
static uint8_t  s_rx_buf[UDS_ISOTP_BUF_MAX];
static uint16_t s_rx_len   = 0;     /* 本帧总长度，0 表示没有进行中的接收 */
static uint16_t s_rx_off   = 0;
static uint8_t  s_rx_sn    = 1;
static uint32_t s_rx_tick  = 0;
static isotp_rx_cb_t s_rx_cb = NULL;

/* ------------------------- 发送侧 ------------------------- */
#define TX_IDLE     0u
#define TX_WAIT_FC  1u
#define TX_SENDING  2u
#define TX_ERROR    3u

static uint8_t  s_tx_buf[UDS_ISOTP_BUF_MAX];
static uint16_t s_tx_len   = 0;
static uint16_t s_tx_off   = 0;
static uint8_t  s_tx_sn    = 1;
static uint8_t  s_tx_state = TX_IDLE;
static uint8_t  s_tx_bs_left = 0xFFu;   /* 0xFF = 不限块 */
static uint32_t s_tx_deadline = 0;
static uint32_t s_tx_next_cf  = 0;

/* 流控帧信息（Tester 回给 ECU 的） */
static uint8_t  s_fc_flag  = 0;
static uint8_t  s_fc_fs    = 0;
static uint8_t  s_fc_bs    = 0;
static uint8_t  s_fc_stmin = 0;

/* STmin 换算成 tick：0x00~0x7F 为毫秒，0xF1~0xF9 为 100~900 微秒
 * 本工程 tick=1ms，微秒档按 0 处理（背靠背连发），实际 ECU 侧可接受 */
static uint32_t stmin_to_ticks(uint8_t stmin)
{
    if (stmin <= 0x7Fu)
    {
        return pdMS_TO_TICKS(stmin);
    }
    if ((stmin >= 0xF1u) && (stmin <= 0xF9u))
    {
        return 0u;
    }
    return pdMS_TO_TICKS(1u);   /* 保留值按最保守的 1ms 处理 */
}
static void isotp_send_fc(uint8_t fs, uint8_t bs, uint8_t stmin)
{
    uint8_t d[8] = {0};
    d[0] = (uint8_t)(0x30u | (fs & 0x0Fu));
    d[1] = bs;
    d[2] = stmin;
    (void)can_if_send(UDS_RESP_ID, d, 3u);
}
static void isotp_rx_reset(void)
{
    s_rx_len = 0;
    s_rx_off = 0;
    s_rx_sn  = 1;
}
static void isotp_deliver(void)
{
    uint16_t len = s_rx_len;
    isotp_rx_reset();
    if (s_rx_cb != NULL)
    {
        s_rx_cb(s_rx_buf, len);
    }
}
/* ------------------------- 对外 ------------------------- */
void isotp_init(void)
{
    memset(s_rx_buf, 0, sizeof(s_rx_buf));
    memset(s_tx_buf, 0, sizeof(s_tx_buf));
    isotp_rx_reset();
    s_tx_state = TX_IDLE;
    s_fc_flag  = 0;
}
void isotp_set_rx_callback(isotp_rx_cb_t cb)
{
    s_rx_cb = cb;
}
uint8_t isotp_tx_busy(void)
{
    return (s_tx_state == TX_WAIT_FC) || (s_tx_state == TX_SENDING);
}
void isotp_rx_frame(const can_frame_t *f)
{
    uint8_t  pci;
    uint16_t len;
    uint16_t n;
    uint8_t  i;

    if ((f == NULL) || (f->dlc == 0u))
    {
        return;
    }
    if (f->id != UDS_REQ_ID)
    {
        return;
    }

    pci = (uint8_t)(f->data[0] & 0xF0u);

    /* ---- 流控帧（0x3）：只对发送侧有意义 ---- */
    if (pci == 0x30u)
    {
        s_fc_fs    = (uint8_t)(f->data[0] & 0x0Fu);
        s_fc_bs    = (f->dlc >= 2u) ? f->data[1] : 0u;
        s_fc_stmin = (f->dlc >= 3u) ? f->data[2] : 0u;
        s_fc_flag  = 1u;
        return;
    }

    /* ---- 单帧（0x0）---- */
    if (pci == 0x00u)
    {
        uint8_t  sf_len = (uint8_t)(f->data[0] & 0x0Fu);
        uint16_t off    = 1u;

        if (sf_len == 0u)            /* 扩展单帧：长度放在第 2 字节 */
        {
            if (f->dlc < 2u) { return; }
            len = f->data[1];
            off = 2u;
        }
        else
        {
            len = sf_len;
        }

        if ((uint16_t)(off + len) > f->dlc) { return; }   /* 长度与 DLC 不符，丢弃 */
        if (len > UDS_ISOTP_BUF_MAX)        { return; }

        if ((len > 0u) && (s_rx_cb != NULL))
        {
            s_rx_cb(&f->data[off], len);
        }
        return;
    }

    /* ---- 首帧（0x1）：多帧报文的开头 ---- */
    if (pci == 0x10u)
    {
        if (f->dlc < 2u) { return; }

        len = (uint16_t)((((uint16_t)f->data[0]) & 0x0Fu) << 8);
        len = (uint16_t)(len | f->data[1]);

        if (len == 0u) { return; }

        if (len > UDS_ISOTP_BUF_MAX)      /* 超过本机缓冲，回溢出流控 */
        {
            s_rx_len = 0u;
            isotp_send_fc(0x02u, 0u, 0u);
            return;
        }

        s_rx_len  = len;
        s_rx_off  = 0u;
        s_rx_sn   = 1u;
        s_rx_tick = HAL_GetTick();

        n = (f->dlc >= 8u) ? 6u : (uint16_t)(f->dlc - 2u);
        for (i = 0u; (i < n) && (s_rx_off < s_rx_len); i++)
        {
            s_rx_buf[s_rx_off++] = f->data[2u + i];
        }

        /* 回 CTS：BS=0 表示后续连续帧不再逐块等流控，STmin=0 表示可连续发 */
        isotp_send_fc(0x00u, 0u, 0u);

        if (s_rx_off >= s_rx_len)
        {
            isotp_deliver();
        }
        return;
    }

    /* ---- 连续帧（0x2）---- */
    if (pci == 0x20u)
    {
        if ((s_rx_len == 0u) || (s_rx_off >= s_rx_len))
        {
            return;                                    /* 没有进行中的接收 */
        }
        if ((HAL_GetTick() - s_rx_tick) > ISOTP_N_CR_MS)
        {
            isotp_rx_reset();                          /* 等连续帧超时 */
            return;
        }

        if ((f->data[0] & 0x0Fu) != s_rx_sn)
        {
            isotp_rx_reset();                          /* 序号不连续，整帧丢弃 */
            return;
        }
        s_rx_sn = (uint8_t)((s_rx_sn + 1u) & 0x0Fu);

        for (i = 0u; (i < 7u) && (s_rx_off < s_rx_len); i++)
        {
            if ((uint16_t)(1u + i) >= f->dlc) { break; }
            s_rx_buf[s_rx_off++] = f->data[1u + i];
        }

        s_rx_tick = HAL_GetTick();

        if (s_rx_off >= s_rx_len)
        {
            isotp_deliver();
        }
        return;
    }
}
uint8_t isotp_send_start(const uint8_t *pdu, uint16_t len)
{
    uint8_t d[8] = {0};

    if ((pdu == NULL) || (len == 0u) || (len > UDS_ISOTP_BUF_MAX))
    {
        return 0u;
    }
    if (isotp_tx_busy())
    {
        return 0u;
    }

    memcpy(s_tx_buf, pdu, len);
    s_tx_len = len;
    s_tx_off = 0u;
    s_tx_sn  = 1u;
    s_fc_flag = 0u;

    /* ---- 单帧：<=7 字节 ---- */
    if (len <= 7u)
    {
        d[0] = (uint8_t)len;
        memcpy(&d[1], pdu, len);
        if (!can_if_send(UDS_RESP_ID, d, (uint8_t)(len + 1u)))
        {
            s_tx_state = TX_ERROR;
            return 0u;
        }
        s_tx_state = TX_IDLE;
        return 1u;
    }

    /* ---- 首帧：>7 字节 ---- */
    d[0] = (uint8_t)(0x10u | ((len >> 8) & 0x0Fu));
    d[1] = (uint8_t)(len & 0xFFu);
    memcpy(&d[2], pdu, 6u);

    if (!can_if_send(UDS_RESP_ID, d, 8u))
    {
        s_tx_state = TX_ERROR;
        return 0u;
    }

    s_tx_off      = 6u;
    s_tx_state    = TX_WAIT_FC;
    s_tx_deadline = HAL_GetTick() + ISOTP_N_BS_MS;
    return 1u;
}
void isotp_tick(void)
{
    uint32_t now = HAL_GetTick();
    uint8_t  d[8] = {0};
    uint16_t remain;
    uint8_t  n;

    /* ---- 等流控 ---- */
    if (s_tx_state == TX_WAIT_FC)
    {
        if (s_fc_flag)
        {
            s_fc_flag = 0u;
            if (s_fc_fs == 0x00u)                    /* CTS：可以继续发 */
            {
                s_tx_bs_left  = (s_fc_bs == 0u) ? 0xFFu : s_fc_bs;
                s_tx_next_cf  = now;
                s_tx_state    = TX_SENDING;
            }
            else if (s_fc_fs == 0x01u)               /* WAIT：对端忙，延长超时 */
            {
                s_tx_deadline = now + ISOTP_N_BS_MS;
            }
            else                                     /* 0x02 OVFLW：对端缓冲不足 */
            {
                s_tx_state = TX_ERROR;
            }
        }
        else if ((int32_t)(now - s_tx_deadline) >= 0)
        {
            s_tx_state = TX_ERROR;
        }
        return;
    }

    if (s_tx_state != TX_SENDING)
    {
        return;
    }

    if ((int32_t)(now - s_tx_next_cf) < 0)
    {
        return;                                      /* STmin 还没到 */
    }

    remain = (uint16_t)(s_tx_len - s_tx_off);
    n = (remain >= 7u) ? 7u : (uint8_t)remain;

    d[0] = (uint8_t)(0x20u | (s_tx_sn & 0x0Fu));
    memcpy(&d[1], &s_tx_buf[s_tx_off], n);

    if (!can_if_send(UDS_RESP_ID, d, (uint8_t)(n + 1u)))
    {
        s_tx_state = TX_ERROR;
        return;
    }

    s_tx_sn  = (uint8_t)((s_tx_sn + 1u) & 0x0Fu);
    s_tx_off = (uint16_t)(s_tx_off + n);
    s_tx_next_cf = now + stmin_to_ticks(s_fc_stmin);

    if (s_tx_off >= s_tx_len)
    {
        s_tx_state = TX_IDLE;
        return;
    }

    /* 块内计数：BS 用完后重新等流控 */
    if (s_tx_bs_left != 0xFFu)
    {
        if (s_tx_bs_left > 0u)
        {
            s_tx_bs_left--;
        }
        if (s_tx_bs_left == 0u)
        {
            s_fc_flag = 0u;
            s_tx_state = TX_WAIT_FC;
            s_tx_deadline = now + ISOTP_N_BS_MS;
        }
    }
}
