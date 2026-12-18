#include "uds_app.h"
#include "can_if.h"
#include "flash_if.h"
#include "isotp.h"
#include "uds_server.h"
#include "uds_did.h"
#include "uds_cfg.h"

#include "FreeRTOS.h"
#include "task.h"

/* 打开后会用 printf 打印每条请求/响应，便于串口自查；量产请关掉 */
#define UDS_APP_DEBUG   1

#if UDS_APP_DEBUG
#include <stdio.h>
#endif

#define UDS_TASK_PRIO     4u
#define UDS_TASK_STACK    512u        /* 字数，512*4 = 2048 字节 */

static TaskHandle_t s_task = NULL;

#if UDS_APP_DEBUG
static void dump(const char *tag, const uint8_t *buf, uint16_t len)
{
    uint16_t i;
    printf("%s[%u] ", tag, (unsigned)len);
    for (i = 0u; i < len; i++)
    {
        printf("%02X ", buf[i]);
    }
    printf("\r\n");
}
#endif

/* ISO-TP 收到完整 PDU 后回调到这里 */
static void uds_app_on_pdu(const uint8_t *pdu, uint16_t len)
{
    uint8_t  resp[UDS_PDU_MAX];
    uint16_t rlen;

    rlen = uds_server_process(pdu, len, resp);

#if UDS_APP_DEBUG
    dump("RX", pdu, len);
    if (rlen > 0u) { dump("TX", resp, rlen); }
#endif

    if (rlen == 0u)
    {
        return;     /* 抑制肯定响应 */
    }

    if (!isotp_send_start(resp, rlen))
    {
#if UDS_APP_DEBUG
        printf("!! isotp busy, response dropped\r\n");
#endif
    }
}

static void uds_task(void *arg)
{
    can_frame_t f;
    uint8_t pr[UDS_PDU_MAX];
    uint16_t plen;
    
    (void)arg;

    for (;;)
    {
        /* 1ms 超时：既能把帧取干净，又给 isotp_tick 提供 1ms 的节拍 */
        if (can_if_recv(&f, 1u))
        {
            isotp_rx_frame(&f);
        }

        isotp_tick();
        uds_server_tick();
        /* 取异步响应：0x31 擦完的 71，或者 7F 31 72 */
        if(uds_server_poll(pr,&plen))
        {
            #if UDS_APP_DEBUG
                dump("TX(late)",pr,plen);
            #endif
            if(!isotp_send_start(pr,plen))
            {
               #if UDS_APP_DEBUG
                    printf("!!late resp dropped\r\n");
                #endif
            }
        }
    }
}

void uds_app_init(void)
{
    uds_did_init();
    uds_server_init();
    isotp_init();
    can_if_init();

    isotp_set_rx_callback(uds_app_on_pdu);

    if (xTaskCreate(uds_task, "UDS", UDS_TASK_STACK, NULL, UDS_TASK_PRIO, &s_task) != pdPASS)
    {
        s_task = NULL;
#if UDS_APP_DEBUG
        printf("!! create UDS task failed, check configTOTAL_HEAP_SIZE\r\n");
#endif
    }

#if UDS_APP_DEBUG
    printf("[UDS] server ready, req=0x%03X resp=0x%03X\r\n",
           (unsigned)UDS_REQ_ID, (unsigned)UDS_RESP_ID);
#endif
}
